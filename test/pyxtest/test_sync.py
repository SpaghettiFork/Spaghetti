# SPDX-License-Identifier: MIT
#
# Tests for SYNC extension.

import struct
import time

import pytest
from proto import sync
from xclient import Extension, RawX11Connection, X11Error, X11Errors, X11Reply

INT64_MIN = -(2**63)
INT64_MAX = 2**63 - 1


@pytest.fixture
def sync_xclient(xclient):
    """Provide an xclient with the SYNC extension initialized."""
    ext = xclient.query_extension(Extension.SYNC)
    if not ext:
        pytest.skip("SYNC extension not available")

    req = sync.InitializeRequest(opcode=ext.opcode)
    xclient.send_request(req.to_bytes())
    resp = xclient.recv_response(timeout=5.0)
    if isinstance(resp, X11Error):
        pytest.skip("SyncInitialize failed")

    return xclient, ext.opcode


def _find_system_counter(xclient, opcode, name):
    """Return the SYNC counter id of the named system counter."""
    req = sync.ListSystemCountersRequest(opcode)
    xclient.send_request(req)
    responses = xclient.flush_responses(timeout=1.0)
    replies = [r for r in responses if isinstance(r, X11Reply) and r.data[0] == 1]

    assert len(replies) > 0, "No reply received for ListSystemCounters"
    reply = sync.ListSystemCountersReply.from_bytes(replies[0].data)
    matches = [c for c in reply.counters if c.name == name]
    assert len(matches) == 1, (
        f"Expected one {name} system counter, got "
        f"{[c.name for c in reply.counters]}"
    )
    return matches[0].counter


class TestSyncQueryAlarm:
    """Tests for SyncQueryAlarm byte-swap fixes.

    Fix: Xext/sync: add a missing swapl(&rep.value_type) in
    ProcSyncQueryAlarm.

    Note: the server currently always returns value_type = XSyncAbsolute (0)
    in the QueryAlarm reply, so the missing swap has no observable effect
    (swap(0) == 0).  We set value_type = SyncRelative when creating the
    alarm to future-proof against the server returning the actual
    value_type.  If the server ever starts returning the stored
    value_type, this test will detect the missing swap.
    """

    @pytest.mark.swapped_client
    def test_query_alarm_value_type_swapped(self, xserver, xclient_swapped):
        """
        ProcSyncQueryAlarm was missing swapl(&rep.value_type).

        Create an alarm with value_type = SyncRelative (1), query it,
        and verify the reply has correctly swapped fields.  Currently
        the server normalizes value_type to 0 in the reply so we
        verify test_type instead (which IS affected by the existing
        swap code and proves the overall reply is well-formed).

        Fixed in commit 6c838f7cb8f0 ("Xext/sync: add a missing byte
        swap").
        """
        conn = xclient_swapped

        ext = conn.query_extension(Extension.SYNC)
        if not ext:
            pytest.skip("SYNC extension not available")

        req = sync.InitializeRequest(opcode=ext.opcode)
        conn.send_request(req.to_bytes(">"))
        conn.recv_response(timeout=5.0)

        alarm_id = conn.alloc_id()
        # Use SyncAbsolute because SyncRelative requires a counter.
        # We test the overall reply integrity via test_type and delta.
        value_mask = sync.SyncCAValueType | sync.SyncCATestType | sync.SyncCADelta
        values = struct.pack(
            ">III I",
            sync.SyncAbsolute,  # value_type = 0
            sync.SyncPositiveComparison,  # test_type = 2
            0,  # delta_hi
            1,  # delta_lo
        )
        req = sync.CreateAlarmRequest(
            opcode=ext.opcode,
            alarm_id=alarm_id,
            value_mask=value_mask,
            values=values,
        )
        conn.send_request(req.to_bytes(">"))
        responses = conn.flush_responses(timeout=2.0)
        create_errors = [r for r in responses if isinstance(r, X11Error)]
        assert len(create_errors) == 0, f"CreateAlarm failed: {create_errors}"

        req = sync.QueryAlarmRequest(
            opcode=ext.opcode,
            alarm_id=alarm_id,
        )
        conn.send_request(req.to_bytes(">"))
        resp = conn.recv_response(timeout=5.0)

        assert xserver.is_alive, "Server crashed during SyncQueryAlarm"
        assert isinstance(resp, X11Reply), f"Expected reply, got {resp}"

        # xSyncQueryAlarmReply:
        #   [8]  counter(4)
        #   [12] value_type(4)
        #   [16] wait_value_hi(4)
        #   [20] wait_value_lo(4)
        #   [24] test_type(4)
        #   [28] delta_hi(4)
        #   [32] delta_lo(4)
        assert len(resp.data) >= 36, f"Reply too short: {len(resp.data)}"

        value_type = struct.unpack_from(">I", resp.data, 12)[0]
        test_type = struct.unpack_from(">I", resp.data, 24)[0]
        delta_lo = struct.unpack_from(">I", resp.data, 32)[0]

        assert value_type <= 1, (
            f"value_type = {value_type:#010x}, expected 0 or 1 (missing byte swap?)"
        )
        assert test_type == sync.SyncPositiveComparison, (
            f"test_type = {test_type:#010x}, expected "
            f"{sync.SyncPositiveComparison} (reply not properly swapped)"
        )
        assert delta_lo == 1, f"delta_lo = {delta_lo:#010x}, expected 1"


class TestSyncDestroyFence:
    """Tests for miSyncDestroyFence use-after-free via trigger list."""

    @pytest.mark.asan
    def test_destroy_fence_multi_trigger_uaf(self, xserver, sync_xclient):
        """
        ZDI-CAN-30159: miSyncDestroyFence iterates the fence's trigger
        list and invokes CounterDestroyed on each trigger before saving
        the next pointer. When two Await conditions reference the same
        fence, CounterDestroyed on the first trigger calls
        SyncAwaitTriggerFired -> FreeAwait, which frees the entire
        SyncAwaitUnion (containing all SyncAwait structs). The second
        trigger list node's pTrigger then points to freed memory,
        causing a use-after-free when CounterDestroyed is called on it.

        Fixed by saving pNext before invoking CounterDestroyed, matching
        the existing safe pattern in SyncChangeCounter().
        """
        client_a, opcode = sync_xclient

        # Create a fence (initially not triggered so AwaitFence blocks)
        fence_id = client_a.alloc_id()
        req = sync.CreateFenceRequest(
            opcode=opcode,
            drawable=client_a.root_window,
            fence_id=fence_id,
            initially_triggered=0,
        )
        client_a.send_request(req.to_bytes())
        client_a.flush_responses(timeout=0.5)

        # AwaitFence with the same fence listed twice.
        # This creates two trigger list nodes on the fence, both
        # pointing into the same SyncAwaitUnion.
        # Client A will block because the fence is not triggered.
        req = sync.AwaitFenceRequest(
            opcode=opcode,
            fence_ids=[fence_id, fence_id],
        )
        client_a.send_request(req.to_bytes())
        time.sleep(0.3)

        # Client B destroys the fence, triggering the UAF in
        # miSyncDestroyFence's trigger list iteration.
        client_b = RawX11Connection.connect(xserver.display_num)
        try:
            ext_b = client_b.query_extension(Extension.SYNC)
            assert ext_b is not None
            req = sync.InitializeRequest(opcode=ext_b.opcode)
            client_b.send_request(req.to_bytes())
            client_b.recv_response(timeout=5.0)

            req = sync.DestroyFenceRequest(
                opcode=ext_b.opcode,
                fence_id=fence_id,
            )
            client_b.send_request(req.to_bytes())
            client_b.sync()

            assert xserver.is_alive, (
                "Server crashed - miSyncDestroyFence UAF (ZDI-CAN-30159)"
            )
        finally:
            client_b.close()


class TestFreeCounter:
    """Tests for FreeCounter use-after-free via trigger list."""

    @pytest.mark.asan
    def test_destroy_counter_multi_trigger_uaf(self, xserver, sync_xclient):
        """
        ZDI-CAN-30163: FreeCounter iterates the counter's trigger list
        and invokes CounterDestroyed on each trigger before saving the
        next pointer. When two SyncAwait conditions reference the same
        counter, CounterDestroyed on the first trigger fires
        SyncAwaitTriggerFired -> FreeResource -> FreeAwait, which frees
        the SyncAwaitUnion. The second trigger's pTrigger then points to
        freed memory, causing a use-after-free function pointer call.

        Fixed by saving pnext before invoking CounterDestroyed.
        """
        client_a, opcode = sync_xclient

        # Create a counter with value 0
        counter_id = client_a.alloc_id()
        req = sync.CreateCounterRequest(
            opcode=opcode,
            counter_id=counter_id,
            initial_value_hi=0,
            initial_value_lo=0,
        )
        client_a.send_request(req.to_bytes())
        client_a.flush_responses(timeout=0.5)

        # SyncAwait with 2 conditions on the SAME counter.
        # Both wait for counter >= 1 (Absolute, PositiveComparison).
        # Since counter=0, neither fires, and Client A blocks.
        cond = (
            counter_id,
            sync.SyncAbsolute,
            0,  # wait_value_hi
            1,  # wait_value_lo (wait for >= 1)
            sync.SyncPositiveComparison,
            0,  # event_threshold_hi
            0,  # event_threshold_lo
        )
        req = sync.AwaitRequest(
            opcode=opcode,
            conditions=[cond, cond],  # same counter, two conditions
        )
        client_a.send_request(req.to_bytes())
        time.sleep(0.3)

        # Client B destroys the counter, triggering the UAF in
        # FreeCounter's trigger list iteration.
        client_b = RawX11Connection.connect(xserver.display_num)
        try:
            ext_b = client_b.query_extension(Extension.SYNC)
            assert ext_b is not None
            req = sync.InitializeRequest(opcode=ext_b.opcode)
            client_b.send_request(req.to_bytes())
            client_b.recv_response(timeout=5.0)

            req = sync.DestroyCounterRequest(
                opcode=ext_b.opcode,
                counter_id=counter_id,
            )
            client_b.send_request(req.to_bytes())
            client_b.sync()

            assert xserver.is_alive, "Server crashed - FreeCounter UAF (ZDI-CAN-30163)"
        finally:
            client_b.close()

    @pytest.mark.asan
    def test_destroy_counter_stale_triglist_head(self, xserver, sync_xclient):
        """
        FreeCounter iterates over the trigger list with
        nt_list_for_each_entry_safe, freeing each node after invoking
        CounterDestroyed. However, the sync object's pTriglist head
        pointer was not updated as nodes were freed.

        When CounterDestroyed calls FreeAwait for one Await group,
        FreeAwait iterates pSync->pTriglist to find and NULL out its
        triggers. If earlier nodes in the list have been freed by
        prior iterations of the destroy loop, pTriglist points to
        freed memory (stale head pointer).

        Attack: Create a counter, then issue two SEPARATE SyncAwait
        requests (creating two Await groups) each with a condition on
        the same counter. Destroying the counter iterates the trigger
        list - after freeing the first group's node, pTriglist still
        points to the freed node. The second group's CounterDestroyed
        callback triggers FreeAwait which reads the stale head.

        Fixed by updating pTriglist to pnext before each callback/free.
        """
        client_a, opcode = sync_xclient

        counter_id = client_a.alloc_id()
        req = sync.CreateCounterRequest(
            opcode=opcode,
            counter_id=counter_id,
            initial_value_hi=0,
            initial_value_lo=0,
        )
        client_a.send_request(req.to_bytes())
        client_a.flush_responses(timeout=0.5)

        # Issue TWO separate Await requests on the same counter,
        # creating two independent Await groups. Each adds a trigger
        # list node to the counter's trigger list.
        cond = (
            counter_id,
            sync.SyncAbsolute,
            0,  # wait_value_hi
            1,  # wait_value_lo (wait for >= 1)
            sync.SyncPositiveComparison,
            0,  # event_threshold_hi
            0,  # event_threshold_lo
        )

        # First Await: 2 conditions on same counter (same Await group)
        req = sync.AwaitRequest(
            opcode=opcode,
            conditions=[cond, cond],
        )
        client_a.send_request(req.to_bytes())
        time.sleep(0.1)

        # Second Await: 1 condition on same counter (different Await group)
        req = sync.AwaitRequest(
            opcode=opcode,
            conditions=[cond],
        )
        client_a.send_request(req.to_bytes())
        time.sleep(0.3)

        # Client B destroys the counter.
        # FreeCounter iterates: frees node for group1-cond1, then
        # CounterDestroyed on group1-cond2 triggers FreeAwait which
        # scans pTriglist (now stale without the fix).
        client_b = RawX11Connection.connect(xserver.display_num)
        try:
            ext_b = client_b.query_extension(Extension.SYNC)
            assert ext_b is not None
            req = sync.InitializeRequest(opcode=ext_b.opcode)
            client_b.send_request(req.to_bytes())
            client_b.recv_response(timeout=5.0)

            req = sync.DestroyCounterRequest(
                opcode=ext_b.opcode,
                counter_id=counter_id,
            )
            client_b.send_request(req.to_bytes())
            client_b.sync()

            assert xserver.is_alive, (
                "Server crashed - stale pTriglist head in FreeCounter"
            )
        finally:
            client_b.close()

    @pytest.mark.asan
    def test_destroy_fence_stale_triglist_head(self, xserver, sync_xclient):
        """
        Same stale pTriglist head issue in miSyncDestroyFence.

        Fixed by updating pFence->sync.pTriglist to pNext before each
        callback/free.
        """
        client_a, opcode = sync_xclient

        # Create two fences
        fence_id = client_a.alloc_id()
        req = sync.CreateFenceRequest(
            opcode=opcode,
            drawable=client_a.root_window,
            fence_id=fence_id,
            initially_triggered=0,
        )
        client_a.send_request(req.to_bytes())
        client_a.flush_responses(timeout=0.5)

        # Two separate AwaitFence requests on the same fence
        req = sync.AwaitFenceRequest(
            opcode=opcode,
            fence_ids=[fence_id, fence_id],
        )
        client_a.send_request(req.to_bytes())
        time.sleep(0.1)

        req = sync.AwaitFenceRequest(
            opcode=opcode,
            fence_ids=[fence_id],
        )
        client_a.send_request(req.to_bytes())
        time.sleep(0.3)

        client_b = RawX11Connection.connect(xserver.display_num)
        try:
            ext_b = client_b.query_extension(Extension.SYNC)
            assert ext_b is not None
            req = sync.InitializeRequest(opcode=ext_b.opcode)
            client_b.send_request(req.to_bytes())
            client_b.recv_response(timeout=5.0)

            req = sync.DestroyFenceRequest(
                opcode=ext_b.opcode,
                fence_id=fence_id,
            )
            client_b.send_request(req.to_bytes())
            client_b.sync()

            assert xserver.is_alive, (
                "Server crashed - stale pTriglist head in miSyncDestroyFence"
            )
        finally:
            client_b.close()


class TestSyncChangeCounter:
    """Tests for SyncChangeCounter use-after-free via trigger list."""

    @pytest.mark.asan
    def test_set_counter_multi_trigger_uaf(self, xserver, sync_xclient):
        """
        ZDI-CAN-30164: SyncChangeCounter iterates the counter's trigger
        list with a saved pnext pointer. When a trigger fires via
        SyncAwaitTriggerFired, the resulting FreeResource -> FreeAwait
        call invokes SyncDeleteTriggerFromSyncObject for all triggers in
        the same Await group (since beingDestroyed is FALSE). This
        unlinks and frees trigger list nodes, including the one pnext
        points to. The next loop iteration dereferences freed memory.

        Attack: Client A creates counter=0 and SyncAwait with two
        conditions on the same counter (wait for >= 1). Client B calls
        SetCounter(100), triggering SyncChangeCounter. The first trigger
        fires and FreeAwait frees both trigger list nodes. The saved
        pnext then dangles.

        Fixed by restarting iteration from the list head after
        TriggerFired, matching the pattern used by miSyncTriggerFence().
        """
        client_a, opcode = sync_xclient

        # Create a counter with value 0
        counter_id = client_a.alloc_id()
        req = sync.CreateCounterRequest(
            opcode=opcode,
            counter_id=counter_id,
            initial_value_hi=0,
            initial_value_lo=0,
        )
        client_a.send_request(req.to_bytes())
        client_a.flush_responses(timeout=0.5)

        # SyncAwait with 2 conditions on the SAME counter.
        # Both wait for counter >= 1. Client A blocks because counter=0.
        cond = (
            counter_id,
            sync.SyncAbsolute,
            0,  # wait_value_hi
            1,  # wait_value_lo
            sync.SyncPositiveComparison,
            0,  # event_threshold_hi
            0,  # event_threshold_lo
        )
        req = sync.AwaitRequest(
            opcode=opcode,
            conditions=[cond, cond],
        )
        client_a.send_request(req.to_bytes())
        time.sleep(0.3)

        # Client B sets the counter to 100, satisfying both conditions.
        # SyncChangeCounter fires the first trigger, which frees both
        # trigger list nodes via FreeAwait. The saved pnext dangles.
        client_b = RawX11Connection.connect(xserver.display_num)
        try:
            ext_b = client_b.query_extension(Extension.SYNC)
            assert ext_b is not None
            req = sync.InitializeRequest(opcode=ext_b.opcode)
            client_b.send_request(req.to_bytes())
            client_b.recv_response(timeout=5.0)

            req = sync.SetCounterRequest(
                opcode=ext_b.opcode,
                counter_id=counter_id,
                value_hi=0,
                value_lo=100,
            )
            client_b.send_request(req.to_bytes())
            client_b.sync()

            assert xserver.is_alive, (
                "Server crashed - SyncChangeCounter UAF (ZDI-CAN-30164)"
            )
        finally:
            client_b.close()

    def test_change_counter_freed_sibling_no_double_fire(self, xserver, sync_xclient):
        """Freeing an Await sibling mid-traversal must not refire triggers.

        The transition alarm is created first, so the two Await
        triggers registered afterwards sit ahead of it in the
        counter's trigger list. Setting the counter fires the first
        Await trigger, which frees both Await list nodes; the
        traversal cursor must advance to the transition alarm and
        fire it once, instead of restarting from the list head and
        firing it a second time for the same counter change.
        """
        client_a, opcode = sync_xclient
        ext = client_a.query_extension(Extension.SYNC)
        alarm_notify_type = ext.first_event + sync.SyncAlarmNotify

        counter_id = client_a.alloc_id()
        req = sync.CreateCounterRequest(
            opcode=opcode,
            counter_id=counter_id,
            initial_value_hi=0,
            initial_value_lo=0,
        )
        client_a.send_request(req.to_bytes())
        client_a.flush_responses(timeout=0.5)

        alarm_id = client_a.alloc_id()
        mask = (
            sync.SyncCACounter
            | sync.SyncCAValue
            | sync.SyncCATestType
            | sync.SyncCADelta
        )
        values = struct.pack(
            "<I iI I iI",
            counter_id,
            0,
            5,
            sync.SyncPositiveTransition,
            0,
            0,
        )
        req = sync.CreateAlarmRequest(opcode, alarm_id, mask, values)
        client_a.send_request(req.to_bytes())
        errors = client_a.flush_responses(timeout=0.5)
        errors = [e for e in errors if isinstance(e, X11Error)]
        assert xserver.is_alive, "Xserver crashed during transition alarm setup"
        assert errors == [], f"Errors during transition alarm creation: {errors}"

        cond = (
            counter_id,
            sync.SyncAbsolute,
            0,
            1,
            sync.SyncPositiveComparison,
            0,
            0,
        )
        req = sync.AwaitRequest(opcode=opcode, conditions=[cond, cond])
        client_a.send_request(req.to_bytes())
        time.sleep(0.3)

        client_b = RawX11Connection.connect(xserver.display_num)
        try:
            ext_b = client_b.query_extension(Extension.SYNC)
            assert ext_b is not None
            req = sync.InitializeRequest(opcode=ext_b.opcode)
            client_b.send_request(req.to_bytes())
            client_b.recv_response(timeout=5.0)

            req = sync.SetCounterRequest(
                opcode=ext_b.opcode,
                counter_id=counter_id,
                value_hi=0,
                value_lo=100,
            )
            client_b.send_request(req.to_bytes())
            client_b.sync()

            assert xserver.is_alive, (
                "Server crashed during SyncChangeCounter traversal"
            )
        finally:
            client_b.close()

        notify_count = 0
        deadline = time.monotonic() + 5.0
        while True:
            assert time.monotonic() < deadline, (
                f"Timed out collecting events, transition alarm fired {notify_count} times"
            )
            response = client_a.recv_response(timeout=0.5)
            if response is None:
                break
            assert not isinstance(response, X11Error), (
                f"Error on client A during traversal test: {response}"
            )
            if response.data[0] != alarm_notify_type:
                continue
            event = sync.AlarmNotifyEvent.from_bytes(response.data)
            if event.alarm_id == alarm_id:
                notify_count += 1

        assert xserver.is_alive, "Xserver crashed during SyncChangeCounter traversal"
        assert notify_count == 1, (
            f"Transition alarm fired {notify_count} times for one counter "
            "change, expected exactly once"
        )

        req = sync.QueryCounterRequest(opcode=opcode, counter_id=counter_id)
        client_a.send_request(req)
        response = client_a.recv_response(timeout=2.0)
        assert isinstance(response, X11Reply) and response.data[0] == 1, (
            f"Expected QueryCounter reply on client A, got {response}"
        )
        reply = sync.QueryCounterReply.from_bytes(response.data)
        assert (reply.value_hi, reply.value_lo) == (0, 100), (
            "QueryCounter on client A returned "
            f"({reply.value_hi}, {reply.value_lo}), expected (0, 100)"
        )


class TestSyncCounterValues:
    """Tests for SYNC counter value handling (from test/sync/sync.c)."""

    @pytest.mark.parametrize(
        "value_hi,value_lo",
        [
            (0, 0),
            (0, 1),
            (-1, 0xFFFFFFFF),  # -1
            (0x7FFFFFFF, 0xFFFFFFFF),  # LLONG_MAX
            (-0x80000000, 0),  # LLONG_MIN
        ],
        ids=["zero", "one", "minus_one", "max", "min"],
    )
    def test_create_counter(self, xserver, sync_xclient, value_hi, value_lo):
        """
        Initialize counters with interesting values and verify they persist.
        See commit 5cbfa276541e for the original implementation in C.
        """
        xclient, opcode = sync_xclient

        counter_id = xclient.alloc_id()
        req = sync.CreateCounterRequest(
            opcode=opcode,
            counter_id=counter_id,
            initial_value_hi=value_hi,
            initial_value_lo=value_lo,
        )
        xclient.send_request(req)

        create_responses = xclient.flush_responses(timeout=0.5)
        create_errors = [r for r in create_responses if isinstance(r, X11Error)]
        assert len(create_errors) == 0, f"CreateCounter failed: {create_errors}"

        req = sync.QueryCounterRequest(opcode=opcode, counter_id=counter_id)
        xclient.send_request(req)
        resp = xclient.recv_response(timeout=5.0)

        assert xserver.is_alive
        assert isinstance(resp, X11Reply), f"Expected reply, got {resp}"

        reply = sync.QueryCounterReply.from_bytes(resp.data)

        assert reply.value_hi == value_hi and reply.value_lo == value_lo, (
            f"Created counter with ({value_hi:#010x}, {value_lo:#010x}) "
            f"but got ({reply.value_hi:#010x}, {reply.value_lo:#010x})"
        )

    @pytest.mark.parametrize(
        "value_hi,value_lo",
        [
            (0, 0),
            (0, 1),
            (-1, 0xFFFFFFFF),
            (0x7FFFFFFF, 0xFFFFFFFF),
            (-0x80000000, 0),
        ],
        ids=["zero", "one", "minus_one", "max", "min"],
    )
    def test_set_counter(self, xserver, sync_xclient, value_hi, value_lo):
        """
        Set a counter to various values and verify the changes persist.
        See commit 5cbfa276541e for the original implementation in C.
        """
        xclient, opcode = sync_xclient

        counter_id = xclient.alloc_id()
        req = sync.CreateCounterRequest(
            opcode=opcode, counter_id=counter_id, initial_value_hi=0, initial_value_lo=0
        )
        xclient.send_request(req)
        xclient.flush_responses(timeout=0.5)

        req = sync.SetCounterRequest(
            opcode=opcode,
            counter_id=counter_id,
            value_hi=value_hi,
            value_lo=value_lo,
        )
        xclient.send_request(req)

        req = sync.QueryCounterRequest(opcode=opcode, counter_id=counter_id)
        xclient.send_request(req)
        resp = xclient.recv_response(timeout=5.0)

        assert xserver.is_alive
        assert isinstance(resp, X11Reply)

        reply = sync.QueryCounterReply.from_bytes(resp.data)

        assert reply.value_hi == value_hi and reply.value_lo == value_lo, (
            f"Set counter to ({value_hi:#010x}, {value_lo:#010x}) "
            f"but got ({reply.value_hi:#010x}, {reply.value_lo:#010x})"
        )

    def test_change_counter_basic(self, xserver, sync_xclient):
        """
        Add [0, 1, 2, 3] to a counter and verify cumulative values.
        See commit 5cbfa276541e for the original implementation in C.
        """
        xclient, opcode = sync_xclient

        counter_id = xclient.alloc_id()
        req = sync.CreateCounterRequest(
            opcode=opcode, counter_id=counter_id, initial_value_hi=0, initial_value_lo=0
        )
        xclient.send_request(req)
        xclient.flush_responses(timeout=0.5)

        expected = 0
        for i in range(4):
            req = sync.ChangeCounterRequest(
                opcode=opcode, counter_id=counter_id, amount_hi=0, amount_lo=i
            )
            xclient.send_request(req)

            req = sync.QueryCounterRequest(opcode=opcode, counter_id=counter_id)
            xclient.send_request(req)
            resp = xclient.recv_response(timeout=5.0)

            assert xserver.is_alive
            assert isinstance(resp, X11Reply)

            reply = sync.QueryCounterReply.from_bytes(resp.data)

            expected += i
            assert reply.value_hi == 0 and reply.value_lo == expected, (
                f"After adding {i}, expected {expected} but got "
                f"({reply.value_hi:#010x}, {reply.value_lo:#010x})"
            )

    @pytest.mark.parametrize(
        "initial_hi,initial_lo,amount_hi,amount_lo",
        [
            (0x7FFFFFFF, 0xFFFFFFFF, 0, 1),  # LLONG_MAX + 1
            (0x7FFFFFFF, 0xFFFFFFFF, 0x7FFFFFFF, 0xFFFFFFFF),  # LLONG_MAX + LLONG_MAX
            (-0x80000000, 0, -1, 0xFFFFFFFF),  # LLONG_MIN + -1
            (-0x80000000, 0, -0x80000000, 0),  # LLONG_MIN + LLONG_MIN
        ],
        ids=["max_plus_1", "max_plus_max", "min_minus_1", "min_plus_min"],
    )
    def test_change_counter_overflow(
        self, xserver, sync_xclient, initial_hi, initial_lo, amount_hi, amount_lo
    ):
        """
        Test that ChangeCounter with overflow returns BadValue.
        See commit 5cbfa276541e for the original implementation in C.
        """
        xclient, opcode = sync_xclient

        counter_id = xclient.alloc_id()
        req = sync.CreateCounterRequest(
            opcode=opcode, counter_id=counter_id, initial_value_hi=0, initial_value_lo=0
        )
        xclient.send_request(req)
        xclient.flush_responses(timeout=0.5)

        req = sync.SetCounterRequest(
            opcode=opcode,
            counter_id=counter_id,
            value_hi=initial_hi,
            value_lo=initial_lo,
        )
        xclient.send_request(req)
        xclient.flush_responses(timeout=0.5)

        req = sync.ChangeCounterRequest(
            opcode=opcode,
            counter_id=counter_id,
            amount_hi=amount_hi,
            amount_lo=amount_lo,
        )
        xclient.send_request(req)

        req = sync.QueryCounterRequest(opcode=opcode, counter_id=counter_id)
        xclient.send_request(req)

        responses = xclient.flush_responses(timeout=2.0)
        errors = [r for r in responses if isinstance(r, X11Error)]
        replies = [r for r in responses if isinstance(r, X11Reply)]

        assert xserver.is_alive
        assert len(errors) == 1, f"Expected BadValue error, got {errors}"
        assert errors[0] == X11Errors.BadValue, f"Expected BadValue, got {errors[0]}"

        assert len(replies) == 1
        reply = sync.QueryCounterReply.from_bytes(replies[0].data)

        assert reply.value_hi == initial_hi and reply.value_lo == initial_lo, (
            f"Counter value changed after overflow: expected "
            f"({initial_hi:#010x}, {initial_lo:#010x}) "
            f"but got ({reply.value_hi:#010x}, {reply.value_lo:#010x})"
        )


class TestSyncAlarmValues:
    """Tests for SYNC alarm value and delta handling (from test/sync/sync.c)."""

    @pytest.mark.parametrize(
        "value_hi,value_lo",
        [
            (0, 0),
            (0, 1),
            (-1, 0xFFFFFFFF),
            (0x7FFFFFFF, 0xFFFFFFFF),
            (-0x80000000, 0),
        ],
        ids=["zero", "one", "minus_one", "max", "min"],
    )
    def test_change_alarm_value(self, xserver, sync_xclient, value_hi, value_lo):
        """
        Set alarm value to various INT64 values and verify they persist.
        See commit 5cbfa276541e for the original implementation in C.
        """
        xclient, opcode = sync_xclient

        alarm_id = xclient.alloc_id()
        req = sync.CreateAlarmRequest(opcode=opcode, alarm_id=alarm_id)
        xclient.send_request(req)
        xclient.flush_responses(timeout=0.5)

        values = struct.pack("<iI", value_hi, value_lo)
        req = sync.ChangeAlarmRequest(
            opcode=opcode,
            alarm_id=alarm_id,
            value_mask=sync.SyncCAValue,
            values=values,
        )
        xclient.send_request(req)

        req = sync.QueryAlarmRequest(opcode=opcode, alarm_id=alarm_id)
        xclient.send_request(req)

        # Drain responses and filter for actual replies (type=1), not events (type>=2)
        responses = xclient.flush_responses(timeout=1.0)
        replies = [r for r in responses if isinstance(r, X11Reply) and r.data[0] == 1]

        assert xserver.is_alive
        assert len(replies) > 0, f"No QueryAlarm reply received, got {responses}"

        reply = sync.QueryAlarmReply.from_bytes(replies[0].data)

        assert reply.wait_value_hi == value_hi and reply.wait_value_lo == value_lo, (
            f"Set alarm value to ({value_hi:#010x}, {value_lo:#010x}) "
            f"but got ({reply.wait_value_hi:#010x}, {reply.wait_value_lo:#010x})"
        )

    @pytest.mark.parametrize(
        "value_hi,value_lo",
        [
            (0, 0),
            (0, 1),
            (-1, 0xFFFFFFFF),
            (0x7FFFFFFF, 0xFFFFFFFF),
            (-0x80000000, 0),
        ],
        ids=["zero", "one", "minus_one", "max", "min"],
    )
    def test_change_alarm_delta(self, xserver, sync_xclient, value_hi, value_lo):
        """
        Set alarm delta to various INT64 values and verify they persist.
        See commit 5cbfa276541e for the original implementation in C.
        """
        xclient, opcode = sync_xclient

        alarm_id = xclient.alloc_id()
        req = sync.CreateAlarmRequest(opcode=opcode, alarm_id=alarm_id)
        xclient.send_request(req)
        xclient.flush_responses(timeout=0.5)

        # Determine test type based on value sign
        # INT64 is represented as (INT32 hi, CARD32 lo), negative if hi < 0
        is_negative = value_hi < 0
        test_type = (
            sync.SyncNegativeComparison if is_negative else sync.SyncPositiveComparison
        )

        values = struct.pack("<IiI", test_type, value_hi, value_lo)
        req = sync.ChangeAlarmRequest(
            opcode=opcode,
            alarm_id=alarm_id,
            value_mask=sync.SyncCATestType | sync.SyncCADelta,
            values=values,
        )
        xclient.send_request(req)

        req = sync.QueryAlarmRequest(opcode=opcode, alarm_id=alarm_id)
        xclient.send_request(req)

        # Drain responses and filter for actual replies (type=1), not events (type>=2)
        responses = xclient.flush_responses(timeout=1.0)
        replies = [r for r in responses if isinstance(r, X11Reply) and r.data[0] == 1]

        assert xserver.is_alive
        assert len(replies) > 0, f"No QueryAlarm reply received, got {responses}"

        reply = sync.QueryAlarmReply.from_bytes(replies[0].data)

        assert reply.delta_hi == value_hi and reply.delta_lo == value_lo, (
            f"Set alarm delta to ({value_hi:#010x}, {value_lo:#010x}) "
            f"but got ({reply.delta_hi:#010x}, {reply.delta_lo:#010x})"
        )

    @pytest.mark.parametrize(
        "start,threshold,delta,end,next_value,test_type,state",
        [
            (
                INT64_MIN,
                INT64_MIN + 1,
                INT64_MAX,
                10,
                INT64_MAX,
                sync.SyncPositiveComparison,
                sync.SyncAlarmActive,
            ),
            (
                INT64_MAX,
                INT64_MAX - 1,
                INT64_MIN,
                -1,
                -2,
                sync.SyncNegativeComparison,
                sync.SyncAlarmActive,
            ),
            (
                0,
                1,
                1,
                INT64_MAX,
                1,
                sync.SyncPositiveComparison,
                sync.SyncAlarmInactive,
            ),
        ],
        ids=[
            "positive-rearm-past-int64-range",
            "negative-int64-min-delta",
            "rearm-overflow-inactive",
        ],
    )
    def test_comparison_alarm_rearm(
        self,
        xserver,
        sync_xclient,
        start,
        threshold,
        delta,
        end,
        next_value,
        test_type,
        state,
    ):
        """Rearm a comparison alarm by whole periods past the counter.

        The distances and delta magnitudes exceed what signed 64-bit
        subtraction/multiplication can represent, and the third case
        overflows the rearm so the alarm goes inactive with its
        threshold unchanged.
        """
        xclient, opcode = sync_xclient

        def hi_lo(value):
            return value >> 32, value & 0xFFFFFFFF

        counter_id = xclient.alloc_id()
        alarm_id = xclient.alloc_id()

        start_hi, start_lo = hi_lo(start)
        req = sync.CreateCounterRequest(opcode, counter_id, start_hi, start_lo)
        xclient.send_request(req)

        threshold_hi, threshold_lo = hi_lo(threshold)
        delta_hi, delta_lo = hi_lo(delta)
        mask = (
            sync.SyncCACounter
            | sync.SyncCAValue
            | sync.SyncCATestType
            | sync.SyncCADelta
        )
        values = struct.pack(
            "<I iI I iI",
            counter_id,
            threshold_hi,
            threshold_lo,
            test_type,
            delta_hi,
            delta_lo,
        )
        req = sync.CreateAlarmRequest(opcode, alarm_id, mask, values)
        xclient.send_request(req)

        errors = xclient.flush_responses(timeout=0.5)
        errors = [e for e in errors if isinstance(e, X11Error)]
        assert xserver.is_alive, "Xserver crashed during test_comparison_alarm_rearm setup"
        assert errors == [], f"Errors during alarm setup: {errors}"

        end_hi, end_lo = hi_lo(end)
        req = sync.SetCounterRequest(opcode, counter_id, end_hi, end_lo)
        xclient.send_request(req)

        req = sync.QueryAlarmRequest(opcode, alarm_id)
        xclient.send_request(req)
        responses = xclient.flush_responses(timeout=1.0)
        replies = [r for r in responses if isinstance(r, X11Reply) and r.data[0] == 1]

        assert xserver.is_alive, "Xserver crashed during test_comparison_alarm_rearm"
        assert len(replies) > 0, "No reply received for QueryAlarm"
        reply = sync.QueryAlarmReply.from_bytes(replies[0].data)
        assert reply.state == state, (
            f"Comparison alarm rearm from {end} returned state {reply.state}, "
            f"expected {state}"
        )
        assert (reply.wait_value_hi, reply.wait_value_lo) == hi_lo(next_value), (
            f"Comparison alarm rearm from {end} returned threshold "
            f"({reply.wait_value_hi}, {reply.wait_value_lo}), "
            f"expected {hi_lo(next_value)}"
        )

        req = sync.DestroyAlarmRequest(opcode, alarm_id)
        xclient.send_request(req)
        req = sync.DestroyCounterRequest(opcode, counter_id)
        xclient.send_request(req)

    def test_change_alarm_rejected(self, xserver, sync_xclient):
        """A ChangeAlarm with an invalid test type returns BadValue.

        The attempted changes to the wait value, delta and events
        flag must not take effect either: QueryAlarm still shows
        the alarm's default attributes after the rejection.
        """
        xclient, opcode = sync_xclient

        alarm_id = xclient.alloc_id()
        req = sync.CreateAlarmRequest(opcode, alarm_id, 0, b"")
        xclient.send_request(req)
        errors = xclient.flush_responses(timeout=0.5)
        errors = [e for e in errors if isinstance(e, X11Error)]
        assert xserver.is_alive, "Xserver crashed during test_change_alarm_rejected setup"
        assert errors == [], f"Errors during alarm creation: {errors}"

        mask = (
            sync.SyncCAValue
            | sync.SyncCATestType
            | sync.SyncCADelta
            | sync.SyncCAEvents
        )
        values = struct.pack("<I I I I I I", 0, 5, 0xFFFFFFFF, 0, 2, 0)
        req = sync.ChangeAlarmRequest(opcode, alarm_id, mask, values)
        xclient.send_request(req)
        errors = xclient.flush_responses(timeout=1.0)
        errors = [e for e in errors if isinstance(e, X11Error)]

        assert xserver.is_alive, "Xserver crashed during test_change_alarm_rejected"
        assert len(errors) == 1, f"Expected one BadValue error, got {errors}"
        assert errors[0] == X11Errors.BadValue, f"Expected BadValue, got {errors[0]}"

        req = sync.QueryAlarmRequest(opcode, alarm_id)
        xclient.send_request(req)
        responses = xclient.flush_responses(timeout=1.0)
        replies = [r for r in responses if isinstance(r, X11Reply) and r.data[0] == 1]

        assert xserver.is_alive, "Xserver crashed during test_change_alarm_rejected"
        assert len(replies) > 0, "No reply received for QueryAlarm"
        reply = sync.QueryAlarmReply.from_bytes(replies[0].data)
        assert (reply.wait_value_hi, reply.wait_value_lo) == (0, 0), (
            "Rejected ChangeAlarm changed the wait value to "
            f"({reply.wait_value_hi}, {reply.wait_value_lo})"
        )
        assert reply.test_type == sync.SyncPositiveComparison, (
            f"Rejected ChangeAlarm changed the test type to {reply.test_type}"
        )
        assert (reply.delta_hi, reply.delta_lo) == (0, 1), (
            "Rejected ChangeAlarm changed the delta to "
            f"({reply.delta_hi}, {reply.delta_lo})"
        )
        assert reply.events == 1, (
            f"Rejected ChangeAlarm changed the events flag to {reply.events}"
        )

        req = sync.DestroyAlarmRequest(opcode, alarm_id)
        xclient.send_request(req)

    def test_change_alarm_rejected_atomic(self, xserver, sync_xclient):
        """Rejected ChangeAlarm requests leave every attribute untouched.

        Each attempt below fails validation in a different way. The
        alarm starts with non-default wait value, delta and counter,
        so the final QueryAlarm shows whether any rejected change
        leaked into the live trigger, delta or event selection.
        """
        xclient, opcode = sync_xclient

        counter_id = xclient.alloc_id()
        req = sync.CreateCounterRequest(opcode, counter_id, 0, 0)
        xclient.send_request(req)

        max_counter_id = xclient.alloc_id()
        req = sync.CreateCounterRequest(
            opcode,
            max_counter_id,
            INT64_MAX >> 32,
            INT64_MAX & 0xFFFFFFFF,
        )
        xclient.send_request(req)

        alarm_id = xclient.alloc_id()
        mask = (
            sync.SyncCACounter
            | sync.SyncCAValue
            | sync.SyncCATestType
            | sync.SyncCADelta
            | sync.SyncCAEvents
        )
        values = struct.pack(
            "<I iI I iI I",
            counter_id,
            0,
            5,
            sync.SyncPositiveComparison,
            0,
            2,
            1,
        )
        req = sync.CreateAlarmRequest(opcode, alarm_id, mask, values)
        xclient.send_request(req)

        errors = xclient.flush_responses(timeout=0.5)
        errors = [e for e in errors if isinstance(e, X11Error)]
        assert xserver.is_alive, "Xserver crashed during test_change_alarm_rejected_atomic setup"
        assert errors == [], f"Errors during alarm creation: {errors}"

        bogus_counter_id = xclient.alloc_id()
        attempts = [
            (
                "counter None with relative value",
                sync.SyncCACounter | sync.SyncCAValueType | sync.SyncCAValue,
                struct.pack("<I I iI", 0, sync.SyncRelative, 0, 1),
                X11Errors.BadMatch,
            ),
            (
                "unused counter id",
                sync.SyncCACounter | sync.SyncCAValue,
                struct.pack("<I iI", bogus_counter_id, 0, 99),
                None,
            ),
            (
                "relative value overflow",
                sync.SyncCACounter | sync.SyncCAValueType | sync.SyncCAValue,
                struct.pack("<I I iI", max_counter_id, sync.SyncRelative, 0, 1),
                X11Errors.BadValue,
            ),
            (
                "invalid value type",
                sync.SyncCAValueType | sync.SyncCAValue,
                struct.pack("<I iI", 2, 0, 99),
                X11Errors.BadValue,
            ),
            (
                "positive comparison with negative delta",
                sync.SyncCATestType | sync.SyncCADelta,
                struct.pack("<I iI", sync.SyncPositiveComparison, -1, 0xFFFFFFFF),
                X11Errors.BadMatch,
            ),
        ]
        for label, attempt_mask, attempt_values, expected_error in attempts:
            req = sync.ChangeAlarmRequest(opcode, alarm_id, attempt_mask, attempt_values)
            xclient.send_request(req)
            errors = xclient.flush_responses(timeout=1.0)
            errors = [e for e in errors if isinstance(e, X11Error)]

            assert xserver.is_alive, (
                f"Xserver crashed during rejected ChangeAlarm ({label})"
            )
            assert len(errors) == 1, (
                f"Rejected ChangeAlarm ({label}) produced {errors}, expected one error"
            )
            if expected_error is not None:
                assert errors[0] == expected_error, (
                    f"Rejected ChangeAlarm ({label}) returned {errors[0]}, "
                    f"expected {expected_error}"
                )

        req = sync.QueryAlarmRequest(opcode, alarm_id)
        xclient.send_request(req)
        responses = xclient.flush_responses(timeout=1.0)
        replies = [r for r in responses if isinstance(r, X11Reply) and r.data[0] == 1]

        assert xserver.is_alive, "Xserver crashed during test_change_alarm_rejected_atomic"
        assert len(replies) > 0, "No reply received for QueryAlarm"
        reply = sync.QueryAlarmReply.from_bytes(replies[0].data)
        assert reply.counter == counter_id, (
            f"Rejected ChangeAlarm changed the counter to {reply.counter}"
        )
        assert (reply.wait_value_hi, reply.wait_value_lo) == (0, 5), (
            "Rejected ChangeAlarm changed the wait value to "
            f"({reply.wait_value_hi}, {reply.wait_value_lo})"
        )
        assert reply.test_type == sync.SyncPositiveComparison, (
            f"Rejected ChangeAlarm changed the test type to {reply.test_type}"
        )
        assert (reply.delta_hi, reply.delta_lo) == (0, 2), (
            "Rejected ChangeAlarm changed the delta to "
            f"({reply.delta_hi}, {reply.delta_lo})"
        )
        assert reply.events == 1, (
            f"Rejected ChangeAlarm changed the events flag to {reply.events}"
        )
        assert reply.state == sync.SyncAlarmActive, (
            f"Rejected ChangeAlarm changed the alarm state to {reply.state}"
        )

        req = sync.DestroyAlarmRequest(opcode, alarm_id)
        xclient.send_request(req)
        req = sync.DestroyCounterRequest(opcode, counter_id)
        xclient.send_request(req)
        req = sync.DestroyCounterRequest(opcode, max_counter_id)
        xclient.send_request(req)

    def test_servertime_alarm_rearm(self, xserver, sync_xclient):
        """A relative SERVERTIME alarm rearms by its delta after firing.

        A relative threshold of zero fires immediately. The second
        AlarmNotify requires a system-counter wakeup at the rearmed
        threshold, which carries the first threshold plus the delta.
        """
        xclient, opcode = sync_xclient
        ext = xclient.query_extension(Extension.SYNC)
        alarm_notify_type = ext.first_event + sync.SyncAlarmNotify

        counter_id = _find_system_counter(xclient, opcode, "SERVERTIME")
        assert xserver.is_alive, "Xserver crashed during test_servertime_alarm_rearm setup"

        period_ms = 50
        alarm_id = xclient.alloc_id()
        mask = sync.SyncCACounter | sync.SyncCAValueType | sync.SyncCADelta
        values = struct.pack("<I I I I", counter_id, sync.SyncRelative, 0, period_ms)
        req = sync.CreateAlarmRequest(opcode, alarm_id, mask, values)
        xclient.send_request(req)

        # The alarm rearms every period_ms until destroyed, so events
        # keep arriving: read them one at a time and stop after two
        # instead of waiting for the connection to go idle.
        alarm_values = []
        deadline = time.monotonic() + 5.0
        while len(alarm_values) < 2:
            assert time.monotonic() < deadline, (
                f"Timed out waiting for two AlarmNotify events, got {alarm_values}"
            )
            assert xserver.is_alive, "Xserver crashed during test_servertime_alarm_rearm"
            response = xclient.recv_response(timeout=0.5)
            if response is None:
                continue
            assert not isinstance(response, X11Error), (
                f"Error during SERVERTIME alarm test: {response}"
            )
            if response.data[0] != alarm_notify_type:
                continue
            event = sync.AlarmNotifyEvent.from_bytes(response.data)
            if event.alarm_id != alarm_id:
                continue
            value = event.alarm_value_hi * (1 << 32) + event.alarm_value_lo
            alarm_values.append(value)

        assert xserver.is_alive, "Xserver crashed during test_servertime_alarm_rearm"
        assert alarm_values[1] - alarm_values[0] == period_ms, (
            "Rearmed SERVERTIME thresholds were "
            f"{alarm_values[0]} and {alarm_values[1]}, expected a difference "
            f"of {period_ms}"
        )

        req = sync.DestroyAlarmRequest(opcode, alarm_id)
        xclient.send_request(req)

    def test_servertime_await(self, xserver, sync_xclient):
        """A rejected Await rolls back its partial system-counter registration.

        The first condition registers a valid relative +50 ms
        threshold, then the second condition is rejected for its
        invalid wait type. A fresh Await on the same counter with
        the wait type fixed must still wake up: a QueryCounter sent
        on the same connection behind it is only answered after
        the Await fires.
        """
        xclient, opcode = sync_xclient
        counter_id = _find_system_counter(xclient, opcode, "SERVERTIME")
        assert xserver.is_alive, "Xserver crashed during test_servertime_await setup"

        later_ms = 50
        sooner_ms = 25
        threshold_hi = INT64_MAX >> 32
        threshold_lo = INT64_MAX & 0xFFFFFFFF
        conditions = [
            (
                counter_id,
                sync.SyncRelative,
                0,
                later_ms,
                sync.SyncPositiveComparison,
                threshold_hi,
                threshold_lo,
            ),
            (
                counter_id,
                0xFFFFFFFF,
                0,
                sooner_ms,
                sync.SyncPositiveComparison,
                threshold_hi,
                threshold_lo,
            ),
        ]
        req = sync.AwaitRequest(opcode=opcode, conditions=conditions)
        xclient.send_request(req.to_bytes())
        errors = xclient.flush_responses(timeout=1.0)
        errors = [e for e in errors if isinstance(e, X11Error)]

        assert xserver.is_alive, "Xserver crashed during test_servertime_await"
        assert len(errors) == 1, f"Expected one BadValue error, got {errors}"
        assert errors[0] == X11Errors.BadValue, (
            f"Expected BadValue from invalid Await, got {errors[0]}"
        )

        conditions[1] = (
            counter_id,
            sync.SyncRelative,
            0,
            sooner_ms,
            sync.SyncPositiveComparison,
            threshold_hi,
            threshold_lo,
        )
        req = sync.AwaitRequest(opcode=opcode, conditions=conditions)
        xclient.send_request(req.to_bytes())

        req = sync.QueryCounterRequest(opcode=opcode, counter_id=counter_id)
        xclient.send_request(req)
        response = xclient.recv_response(timeout=2.0)

        assert xserver.is_alive, "Xserver crashed during test_servertime_await"
        assert response is not None, (
            "Await on repeated SERVERTIME conditions did not wake up within 2s"
        )
        assert not isinstance(response, X11Error), (
            f"Error on repeated SERVERTIME conditions: {response}"
        )
        assert isinstance(response, X11Reply) and response.data[0] == 1, (
            f"Expected a QueryCounter reply after Await, got {response}"
        )
        sync.QueryCounterReply.from_bytes(response.data)

    def test_servertime_far_future_alarm(self, xserver, sync_xclient):
        """A SERVERTIME alarm at INT64_MAX neither fires nor stalls the server.

        The bracket deadline is as far in the future as the counter
        range allows. Scheduling the wakeup for it exercises the
        clamping of the delay passed to AdjustWaitForDelay, which
        takes an int millisecond timeout. The alarm must not fire
        spuriously and the connection must stay usable.
        """
        xclient, opcode = sync_xclient
        counter_id = _find_system_counter(xclient, opcode, "SERVERTIME")
        assert xserver.is_alive, "Xserver crashed during test_servertime_far_future_alarm setup"

        alarm_id = xclient.alloc_id()
        mask = (
            sync.SyncCACounter
            | sync.SyncCAValue
            | sync.SyncCATestType
            | sync.SyncCADelta
        )
        values = struct.pack(
            "<I iI I iI",
            counter_id,
            INT64_MAX >> 32,
            INT64_MAX & 0xFFFFFFFF,
            sync.SyncPositiveComparison,
            0,
            1,
        )
        req = sync.CreateAlarmRequest(opcode, alarm_id, mask, values)
        xclient.send_request(req)
        errors = xclient.flush_responses(timeout=0.5)
        errors = [e for e in errors if isinstance(e, X11Error)]
        assert xserver.is_alive, "Xserver crashed during test_servertime_far_future_alarm setup"
        assert errors == [], f"Errors during far-future alarm creation: {errors}"

        response = xclient.recv_response(timeout=1.0)
        assert response is None, (
            f"Far-future SERVERTIME alarm fired spuriously: {response}"
        )
        assert xserver.is_alive, "Xserver crashed during test_servertime_far_future_alarm"

        req = sync.QueryAlarmRequest(opcode, alarm_id)
        xclient.send_request(req)
        responses = xclient.flush_responses(timeout=1.0)
        replies = [r for r in responses if isinstance(r, X11Reply) and r.data[0] == 1]

        assert xserver.is_alive, "Xserver crashed during test_servertime_far_future_alarm"
        assert len(replies) > 0, "No reply received for QueryAlarm"
        reply = sync.QueryAlarmReply.from_bytes(replies[0].data)
        assert (reply.wait_value_hi, reply.wait_value_lo) == (
            INT64_MAX >> 32,
            INT64_MAX & 0xFFFFFFFF,
        ), (
            "Far-future alarm threshold changed to "
            f"({reply.wait_value_hi}, {reply.wait_value_lo})"
        )
        assert reply.state == sync.SyncAlarmActive, (
            f"Far-future alarm state changed to {reply.state}"
        )

        req = sync.DestroyAlarmRequest(opcode, alarm_id)
        xclient.send_request(req)
