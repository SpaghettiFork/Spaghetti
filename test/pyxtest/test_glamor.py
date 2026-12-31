# SPDX-License-Identifier: MIT
#
# Security tests for glamor font rendering vulnerabilities.

import os
import struct
import tempfile

import pytest
from proto import pcf, render, x11
from xclient import Extension, X11Error, X11Reply


class TestGlamorFontAtlas:
    """Tests for glamor_font_get atlas overflow vulnerabilities.

    ZDI-CAN-30498: glamor_font_get() computes the atlas slot size from
    the font's declared maxbounds, but copies each glyph's bitmap
    using the per-glyph metrics (GLYPHHEIGHTPIXELS/GLYPHWIDTHBYTES).

    The PCF parser in libXfont2 does not recompute maxbounds from
    per-glyph data (only the BDF parser does), so the file's declared
    maxbounds values are trusted as-is.  A crafted PCF font can set
    per-glyph metrics that exceed or underflow maxbounds, causing
    heap buffer overflows or integer wrapping in the atlas memcpy
    loop.

    The fix rejects fonts where any per-glyph metric exceeds maxbounds
    (or is negative), falling back to software rendering.
    """

    @pytest.mark.xorg_only
    @pytest.mark.asan
    @pytest.mark.parametrize(
        "max_lsb, max_rsb, max_ascent, max_descent, "
        "glyph_lsb, glyph_rsb, glyph_ascent, glyph_descent",
        [
            pytest.param(
                0,
                4,
                4,
                0,
                0,
                100,
                100,
                0,
                id="exceeds_maxbounds",
            ),
            pytest.param(
                0,
                8,
                8,
                0,
                0,
                8,
                10,
                -20,
                id="negative_height",
            ),
            pytest.param(
                0,
                8,
                8,
                0,
                10,
                0,
                8,
                0,
                id="negative_width",
            ),
        ],
    )
    def test_malicious_glyph_metrics(
        self,
        xserver,
        xclient,
        max_lsb,
        max_rsb,
        max_ascent,
        max_descent,
        glyph_lsb,
        glyph_rsb,
        glyph_ascent,
        glyph_descent,
    ):
        """
        Crafted PCF font with per-glyph metrics that violate the
        maxbounds invariant.  Without the fix, glamor_font_get()
        overflows the atlas buffer or wraps unsigned loop counters.

        Three variants:
        - exceeds_maxbounds: per-glyph 100x100 vs maxbounds 4x4,
          memcpy writes past the atlas buffer.
        - negative_height: ascent + descent < 0, loop counter wraps
          to ~4 billion via ``(unsigned) gh``.
        - negative_width: rsb - lsb < 0, GLYPHWIDTHBYTES is negative,
          memcpy size wraps to SIZE_MAX.

        Fixed in commit bb9b4f2333 ("glamor: clamp per-glyph metrics
        to maxbounds in font atlas").
        """
        font_data, xlfd = pcf.build_evil_pcf(
            max_lsb=max_lsb,
            max_rsb=max_rsb,
            max_ascent=max_ascent,
            max_descent=max_descent,
            glyph_lsb=glyph_lsb,
            glyph_rsb=glyph_rsb,
            glyph_ascent=glyph_ascent,
            glyph_descent=glyph_descent,
            char_code=0x21,
        )

        with tempfile.TemporaryDirectory(prefix="pyxtest-font-") as font_dir:
            font_path = os.path.join(font_dir, "evil.pcf")
            with open(font_path, "wb") as f:
                f.write(font_data)

            fonts_dir_path = os.path.join(font_dir, "fonts.dir")
            with open(fonts_dir_path, "w") as f:
                f.write("1\n")
                f.write(f"evil.pcf {xlfd}\n")

            # Prepend our malicious font directory to the font path,
            # keeping built-ins so the server can still find cursor
            # fonts etc.
            xclient.send_request(x11.SetFontPathRequest(paths=[font_dir, "built-ins"]))
            resp = xclient.sync()
            if isinstance(resp, X11Error):
                pytest.skip(f"SetFontPath failed (error {resp.error_code})")

            # Open the malicious font
            fid = xclient.alloc_id()
            xclient.send_request(x11.OpenFontRequest(fid=fid, name=xlfd))
            resp = xclient.sync()
            if isinstance(resp, X11Error):
                pytest.skip(f"OpenFont failed (error {resp.error_code})")

            # Create a pixmap on the default screen (glamor-backed).
            # Drawing on a pixmap ensures the glamor acceleration path
            # is used rather than a potential fallback.
            pix_id = xclient.alloc_id()
            xclient.send_request(
                x11.CreatePixmapRequest(
                    pid=pix_id,
                    drawable=xclient.root_window,
                    width=64,
                    height=64,
                    depth=xclient.root_depth,
                )
            )

            # Create a GC with the malicious font
            gc_id = xclient.alloc_id()
            xclient.send_request(
                x11.CreateGCRequest(
                    cid=gc_id,
                    drawable=pix_id,
                    values={x11.CreateGCRequest.GCFont: fid},
                )
            )
            resp = xclient.sync()
            if isinstance(resp, X11Error):
                pytest.skip(f"CreatePixmap/CreateGC failed (error {resp.error_code})")

            # Draw text using the malicious font on the pixmap.
            # This triggers glamor_font_get() which builds the font
            # atlas.  Character '!' is at code point 0x21 which
            # matches our font's single encoded glyph.
            xclient.send_request(
                x11.PolyText8Request(
                    drawable=pix_id,
                    gc=gc_id,
                    x=10,
                    y=30,
                    string="!",
                )
            )
            xclient.sync()

            assert xserver.is_alive, (
                "Server crashed - glamor_font_get heap corruption "
                "due to malicious per-glyph metrics (ZDI-CAN-30498)"
            )

class TestGlamorCompositeRepeatingClip:
    """A repeating picture must draw when the clip starts away from origin.

    glamor_composite_clipped_region() used the request origin rather than
    the clipped extent origin when checking whether a composite could use
    glamor_copy(). A clip region starting at x=64 with width 64 passed the
    bounds check for a 64-wide source but the copy read from x=64..127.
    """

    def test_repeat_clip_offset(self, xserver, xclient):
        conn = xclient
        ext = conn.query_extension(Extension.RENDER)
        if not ext:
            pytest.skip("RENDER extension not available")

        conn.send_request(render.QueryVersionRequest(opcode=ext.opcode))
        resp = conn.recv_response(timeout=5.0)
        if not isinstance(resp, X11Reply):
            pytest.skip("Render QueryVersion failed")

        conn.send_request(render.QueryPictFormatsRequest(opcode=ext.opcode))
        resp = conn.recv_response(timeout=5.0)
        assert isinstance(resp, X11Reply), "QueryPictFormats failed"
        formats = render.QueryPictFormatsReply.from_reply(
            resp.data, conn._byte_order
        )
        format_id = 0
        for fmt in formats.formats:
            if fmt.type == 1 and fmt.depth == conn.root_depth:
                format_id = fmt.id
                break
        if format_id == 0:
            pytest.skip("No PictFormat matching the root depth")

        tile = conn.create_pixmap(width=64, height=64)
        dest = conn.create_pixmap(width=128, height=64)

        tile_gc = conn.alloc_id()
        conn.send_request(
            x11.CreateGCRequest(
                cid=tile_gc,
                drawable=tile,
                values={x11.CreateGCRequest.GCForeground: 0xFFFFFF},
            )
        )
        conn.send_request(
            x11.PolyFillRectangleRequest(
                drawable=tile,
                gc=tile_gc,
                rectangles=[(0, 0, 64, 64)],
            )
        )

        dest_gc = conn.alloc_id()
        conn.send_request(
            x11.CreateGCRequest(
                cid=dest_gc,
                drawable=dest,
                values={x11.CreateGCRequest.GCForeground: 0},
            )
        )
        conn.send_request(
            x11.PolyFillRectangleRequest(
                drawable=dest,
                gc=dest_gc,
                rectangles=[(0, 0, 128, 64)],
            )
        )

        src_pic = conn.alloc_id()
        dst_pic = conn.alloc_id()
        conn.send_request(
            render.CreatePictureRequest(
                opcode=ext.opcode,
                picture_id=src_pic,
                drawable=tile,
                format_id=format_id,
                values={
                    render.CreatePictureRequest.CPRepeat:
                        render.CreatePictureRequest.RepeatNormal,
                },
            )
        )
        resp = conn.sync()
        assert not isinstance(resp, X11Error), f"CreatePicture src failed: {resp}"
        conn.send_request(
            render.CreatePictureRequest(
                opcode=ext.opcode,
                picture_id=dst_pic,
                drawable=dest,
                format_id=format_id,
            )
        )
        resp = conn.sync()
        assert not isinstance(resp, X11Error), f"CreatePicture dst failed: {resp}"
        conn.send_request(
            render.SetPictureClipRectanglesRequest(
                opcode=ext.opcode,
                picture=dst_pic,
                rectangles=[(64, 0, 64, 64)],
            )
        )
        conn.send_request(
            render.CompositeRequest(
                opcode=ext.opcode,
                op=1,  # PictOpSrc
                src=src_pic,
                mask=0,
                dst=dst_pic,
                width=128,
                height=64,
            )
        )

        resp = conn.sync()
        assert not isinstance(resp, X11Error), f"Composite failed: {resp}"
        assert xserver.is_alive, "Server crashed during clipped composite"

        conn.send_request(
            x11.GetImageRequest(
                format=2,  # ZPixmap
                drawable=dest,
                x=96,
                y=0,
                width=1,
                height=1,
                plane_mask=0xFFFFFFFF,
            )
        )
        resp = conn.recv_response(timeout=5.0)
        assert isinstance(resp, X11Reply), "GetImage failed"
        pixel = struct.unpack_from(f"{conn._byte_order}I", resp.data, 32)[0]
        assert (pixel & 0xFFFFFF) == 0xFFFFFF, (
            f"clipped repeating composite drew {pixel:#x}, expected white"
        )
