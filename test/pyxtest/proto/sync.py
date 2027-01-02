# SPDX-License-Identifier: MIT
#
# SYNC extension protocol request builders.

import struct
from dataclasses import dataclass

# SYNC minor opcodes
SyncInitialize = 0
SyncListSystemCounters = 1
SyncCreateCounter = 2
SyncSetCounter = 3
SyncChangeCounter = 4
SyncQueryCounter = 5
SyncDestroyCounter = 6
SyncAwait = 7
SyncCreateAlarm = 8
SyncChangeAlarm = 9
SyncQueryAlarm = 10
SyncDestroyAlarm = 11
SyncSetPriority = 12
SyncGetPriority = 13
SyncCreateFence = 14
SyncTriggerFence = 15
SyncResetFence = 16
SyncDestroyFence = 17
SyncQueryFence = 18
SyncAwaitFence = 19

# SYNC alarm value mask bits
SyncCACounter = 1 << 0
SyncCAValueType = 1 << 1
SyncCAValue = 1 << 2
SyncCATestType = 1 << 3
SyncCADelta = 1 << 4
SyncCAEvents = 1 << 5

# Value types
SyncAbsolute = 0
SyncRelative = 1

# Test types
SyncPositiveTransition = 0
SyncNegativeTransition = 1
SyncPositiveComparison = 2
SyncNegativeComparison = 3

# Alarm states
SyncAlarmActive = 0
SyncAlarmInactive = 1
SyncAlarmDestroyed = 2

# Event offsets from the extension first_event
SyncCounterNotify = 0
SyncAlarmNotify = 1


@dataclass
class InitializeRequest:
    """SyncInitialize request."""

    opcode: int
    major: int = 3
    minor: int = 1

    def to_bytes(self, byte_order: str = "<") -> bytes:
        return struct.pack(
            f"{byte_order}BBHBB xx",
            self.opcode,
            SyncInitialize,
            2,  # 8 bytes = 2 words
            self.major,
            self.minor,
        )


@dataclass
class ListSystemCountersRequest:
    """SyncListSystemCounters request (4 bytes)."""

    opcode: int

    def to_bytes(self, byte_order: str = "<") -> bytes:
        return struct.pack(
            f"{byte_order}BBH",
            self.opcode,
            SyncListSystemCounters,
            1,  # length = 1 word
        )


@dataclass
class CreateAlarmRequest:
    """SyncCreateAlarm request.

    value_mask selects which attributes are present in the value list.
    """

    opcode: int
    alarm_id: int
    value_mask: int = 0
    values: bytes = b""

    def to_bytes(self, byte_order: str = "<") -> bytes:
        total = 12 + len(self.values)
        pad_len = (4 - total % 4) % 4
        length = (total + pad_len) // 4

        header = struct.pack(
            f"{byte_order}BBH I I",
            self.opcode,
            SyncCreateAlarm,
            length,
            self.alarm_id,
            self.value_mask,
        )
        return header + self.values + b"\x00" * pad_len


@dataclass
class ChangeAlarmRequest:
    """SyncChangeAlarm request.

    value_mask selects which attributes are present in the value list.
    """

    opcode: int
    alarm_id: int
    value_mask: int = 0
    values: bytes = b""

    def to_bytes(self, byte_order: str = "<") -> bytes:
        total = 12 + len(self.values)
        pad_len = (4 - total % 4) % 4
        length = (total + pad_len) // 4

        header = struct.pack(
            f"{byte_order}BBH I I",
            self.opcode,
            SyncChangeAlarm,
            length,
            self.alarm_id,
            self.value_mask,
        )
        return header + self.values + b"\x00" * pad_len


@dataclass
class QueryAlarmRequest:
    """SyncQueryAlarm request."""

    opcode: int
    alarm_id: int

    def to_bytes(self, byte_order: str = "<") -> bytes:
        return struct.pack(
            f"{byte_order}BBH I",
            self.opcode,
            SyncQueryAlarm,
            2,
            self.alarm_id,
        )


@dataclass
class DestroyAlarmRequest:
    """SyncDestroyAlarm request (8 bytes)."""

    opcode: int
    alarm_id: int

    def to_bytes(self, byte_order: str = "<") -> bytes:
        return struct.pack(
            f"{byte_order}BBH I",
            self.opcode,
            SyncDestroyAlarm,
            2,  # length = 2 words
            self.alarm_id,
        )


@dataclass
class CreateCounterRequest:
    """SyncCreateCounter request (16 bytes)."""

    opcode: int
    counter_id: int
    initial_value_hi: int = 0
    initial_value_lo: int = 0

    def to_bytes(self, byte_order: str = "<") -> bytes:
        return struct.pack(
            f"{byte_order}BBH I iI",
            self.opcode,
            SyncCreateCounter,
            4,  # length = 4 words
            self.counter_id,
            self.initial_value_hi,
            self.initial_value_lo,
        )


@dataclass
class QueryCounterRequest:
    """SyncQueryCounter request (8 bytes)."""

    opcode: int
    counter_id: int

    def to_bytes(self, byte_order: str = "<") -> bytes:
        return struct.pack(
            f"{byte_order}BBH I",
            self.opcode,
            SyncQueryCounter,
            2,  # length = 2 words
            self.counter_id,
        )


@dataclass
class SetCounterRequest:
    """SyncSetCounter request (16 bytes)."""

    opcode: int
    counter_id: int
    value_hi: int = 0
    value_lo: int = 0

    def to_bytes(self, byte_order: str = "<") -> bytes:
        return struct.pack(
            f"{byte_order}BBH I iI",
            self.opcode,
            SyncSetCounter,
            4,  # length = 4 words
            self.counter_id,
            self.value_hi,
            self.value_lo,
        )


@dataclass
class ChangeCounterRequest:
    """SyncChangeCounter request (16 bytes)."""

    opcode: int
    counter_id: int
    amount_hi: int = 0
    amount_lo: int = 0

    def to_bytes(self, byte_order: str = "<") -> bytes:
        return struct.pack(
            f"{byte_order}BBH I iI",
            self.opcode,
            SyncChangeCounter,
            4,  # length = 4 words
            self.counter_id,
            self.amount_hi,
            self.amount_lo,
        )


@dataclass
class DestroyCounterRequest:
    """SyncDestroyCounter request (8 bytes)."""

    opcode: int
    counter_id: int

    def to_bytes(self, byte_order: str = "<") -> bytes:
        return struct.pack(
            f"{byte_order}BBH I",
            self.opcode,
            SyncDestroyCounter,
            2,  # length = 2 words
            self.counter_id,
        )


@dataclass
class AwaitRequest:
    """SyncAwait request with variable number of wait conditions.

    Each wait condition is 28 bytes:
      counter(4) + value_type(4) + wait_value_hi(4) + wait_value_lo(4) +
      test_type(4) + event_threshold_hi(4) + event_threshold_lo(4)
    """

    opcode: int
    conditions: list[tuple[int, int, int, int, int, int, int]]
    """List of (counter, value_type, wait_hi, wait_lo, test_type, thresh_hi, thresh_lo)"""

    def to_bytes(self, byte_order: str = "<") -> bytes:
        n = len(self.conditions)
        total_bytes = 4 + n * 28
        length = total_bytes // 4

        header = struct.pack(
            f"{byte_order}BBH",
            self.opcode,
            SyncAwait,
            length,
        )

        payload = b""
        for (
            counter,
            vtype,
            wait_hi,
            wait_lo,
            ttype,
            thresh_hi,
            thresh_lo,
        ) in self.conditions:
            payload += struct.pack(
                f"{byte_order}I I iI I iI",
                counter,
                vtype,
                wait_hi,
                wait_lo,
                ttype,
                thresh_hi,
                thresh_lo,
            )

        return header + payload


@dataclass
class CreateFenceRequest:
    """SyncCreateFence request (16 bytes)."""

    opcode: int
    drawable: int
    fence_id: int
    initially_triggered: int = 0

    def to_bytes(self, byte_order: str = "<") -> bytes:
        return struct.pack(
            f"{byte_order}BBH I I B xxx",
            self.opcode,
            SyncCreateFence,
            4,  # length = 4 words
            self.drawable,
            self.fence_id,
            self.initially_triggered,
        )


@dataclass
class DestroyFenceRequest:
    """SyncDestroyFence request (8 bytes)."""

    opcode: int
    fence_id: int

    def to_bytes(self, byte_order: str = "<") -> bytes:
        return struct.pack(
            f"{byte_order}BBH I",
            self.opcode,
            SyncDestroyFence,
            2,  # length = 2 words
            self.fence_id,
        )


@dataclass
class AwaitFenceRequest:
    """SyncAwaitFence request with variable number of fence IDs."""

    opcode: int
    fence_ids: list[int]

    def to_bytes(self, byte_order: str = "<") -> bytes:
        n = len(self.fence_ids)
        length = 1 + n  # 1 word header + n words of fence IDs

        header = struct.pack(
            f"{byte_order}BBH",
            self.opcode,
            SyncAwaitFence,
            length,
        )

        payload = b""
        for fid in self.fence_ids:
            payload += struct.pack(f"{byte_order}I", fid)

        return header + payload


# Reply parsers


@dataclass
class QueryCounterReply:
    """xSyncQueryCounterReply (32 bytes total).

    typedef struct {
        BYTE    type;
        CARD8   unused;
        CARD16  sequenceNumber;
        CARD32  length;
        INT32   value_hi;
        CARD32  value_lo;
        CARD32  pad0;
        CARD32  pad1;
        CARD32  pad2;
        CARD32  pad3;
    } xSyncQueryCounterReply;
    """

    sequence: int
    value_hi: int
    value_lo: int

    @classmethod
    def from_bytes(cls, data: bytes, byte_order: str = "<") -> "QueryCounterReply":
        if len(data) < 32:
            raise ValueError(f"QueryCounterReply requires 32 bytes, got {len(data)}")

        sequence = struct.unpack_from(f"{byte_order}H", data, 2)[0]
        value_hi = struct.unpack_from(f"{byte_order}i", data, 8)[0]
        value_lo = struct.unpack_from(f"{byte_order}I", data, 12)[0]

        return cls(sequence=sequence, value_hi=value_hi, value_lo=value_lo)


@dataclass
class QueryAlarmReply:
    """xSyncQueryAlarmReply (40 bytes total).

    typedef struct {
        BYTE    type;
        CARD8   unused;
        CARD16  sequenceNumber;
        CARD32  length;
        XSyncCounter counter;
        CARD32  value_type;
        INT32   wait_value_hi;
        CARD32  wait_value_lo;
        CARD32  test_type;
        INT32   delta_hi;
        CARD32  delta_lo;
        BOOL    events;
        BYTE    state;
        BYTE    pad0;
        BYTE    pad1;
    } xSyncQueryAlarmReply;
    """

    sequence: int
    counter: int
    value_type: int
    wait_value_hi: int
    wait_value_lo: int
    test_type: int
    delta_hi: int
    delta_lo: int
    events: int
    state: int

    @classmethod
    def from_bytes(cls, data: bytes, byte_order: str = "<") -> "QueryAlarmReply":
        if len(data) < 40:
            raise ValueError(f"QueryAlarmReply requires 40 bytes, got {len(data)}")

        sequence = struct.unpack_from(f"{byte_order}H", data, 2)[0]
        counter = struct.unpack_from(f"{byte_order}I", data, 8)[0]
        value_type = struct.unpack_from(f"{byte_order}I", data, 12)[0]
        wait_value_hi = struct.unpack_from(f"{byte_order}i", data, 16)[0]
        wait_value_lo = struct.unpack_from(f"{byte_order}I", data, 20)[0]
        test_type = struct.unpack_from(f"{byte_order}I", data, 24)[0]
        delta_hi = struct.unpack_from(f"{byte_order}i", data, 28)[0]
        delta_lo = struct.unpack_from(f"{byte_order}I", data, 32)[0]
        events = data[36]
        state = data[37]

        return cls(
            sequence=sequence,
            counter=counter,
            value_type=value_type,
            wait_value_hi=wait_value_hi,
            wait_value_lo=wait_value_lo,
            test_type=test_type,
            delta_hi=delta_hi,
            delta_lo=delta_lo,
            events=events,
            state=state,
        )


@dataclass
class SystemCounter:
    """One xSyncSystemCounter entry from a ListSystemCounters reply."""

    counter: int
    resolution_hi: int
    resolution_lo: int
    name: str


@dataclass
class ListSystemCountersReply:
    """xSyncListSystemCountersReply plus its variable-length entries.

    Each entry is 14 bytes (counter, resolution hi/lo, name length)
    followed by the name, padded to a 4-byte boundary from the start
    of the entry.
    """

    sequence: int
    counters: list[SystemCounter]

    @classmethod
    def from_bytes(cls, data: bytes, byte_order: str = "<") -> "ListSystemCountersReply":
        if len(data) < 32:
            raise ValueError(
                f"ListSystemCountersReply requires 32 bytes, got {len(data)}"
            )

        sequence = struct.unpack_from(f"{byte_order}H", data, 2)[0]
        n_counters = struct.unpack_from(f"{byte_order}i", data, 8)[0]

        counters = []
        offset = 32
        for _ in range(n_counters):
            counter, resolution_hi, resolution_lo, name_len = struct.unpack_from(
                f"{byte_order}IiIH", data, offset
            )
            name_start = offset + 14
            name = data[name_start : name_start + name_len].decode(
                "ascii", errors="replace"
            )
            counters.append(
                SystemCounter(
                    counter=counter,
                    resolution_hi=resolution_hi,
                    resolution_lo=resolution_lo,
                    name=name,
                )
            )
            offset += (14 + name_len + 3) & ~3

        return cls(sequence=sequence, counters=counters)


@dataclass
class AlarmNotifyEvent:
    """xSyncAlarmNotifyEvent (32 bytes)."""

    kind: int
    sequence: int
    alarm_id: int
    counter_value_hi: int
    counter_value_lo: int
    alarm_value_hi: int
    alarm_value_lo: int
    time: int
    state: int

    @classmethod
    def from_bytes(cls, data: bytes, byte_order: str = "<") -> "AlarmNotifyEvent":
        if len(data) < 32:
            raise ValueError(f"AlarmNotifyEvent requires 32 bytes, got {len(data)}")

        kind = data[1]
        sequence = struct.unpack_from(f"{byte_order}H", data, 2)[0]
        alarm_id = struct.unpack_from(f"{byte_order}I", data, 4)[0]
        counter_value_hi = struct.unpack_from(f"{byte_order}i", data, 8)[0]
        counter_value_lo = struct.unpack_from(f"{byte_order}I", data, 12)[0]
        alarm_value_hi = struct.unpack_from(f"{byte_order}i", data, 16)[0]
        alarm_value_lo = struct.unpack_from(f"{byte_order}I", data, 20)[0]
        time = struct.unpack_from(f"{byte_order}I", data, 24)[0]
        state = data[28]

        return cls(
            kind=kind,
            sequence=sequence,
            alarm_id=alarm_id,
            counter_value_hi=counter_value_hi,
            counter_value_lo=counter_value_lo,
            alarm_value_hi=alarm_value_hi,
            alarm_value_lo=alarm_value_lo,
            time=time,
            state=state,
        )
