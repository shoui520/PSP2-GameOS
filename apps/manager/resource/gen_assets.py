#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 shoui520
"""
Extract, compose, and convert GameOS UI and LiveArea assets from a 3.65-CEX
firmware dump and local background art into <out_dir> for psp2cxml-tool.
"""

import colorsys
import io
import os
import shutil
import struct
import sys
import zlib

import numpy as np
from PIL import Image, features

ICON0_SIZE = 128
ICON0_CENTER = 63.5
ICON0_RADIUS = 64.0
ICON0_INNER_RADIUS = 61.5
ICON0_CTRL_SCALE = 1.92
ICON0_CTRL_Y_OFFSET = 1

GATE_WIDTH = 280
GATE_HEIGHT = 158
GATE_CIRCLE_CX = 178.56
GATE_CIRCLE_CY = 38.46
GATE_CIRCLE_R = 127.12
GATE_CTRL_SCALE = 3.60
GATE_CTRL_CY = 68.0
GATE_BACKDROP_SAMPLE_COLS = 45

TEX_BG_WIDTH = 960
TEX_BG_HEIGHT = 544
BG0_WIDTH = 840
BG0_HEIGHT = 500

GIM_FMT_RGBA8888 = 3
GIM_FMT_INDEX8 = 5
CTRL_ICON_HID = 0xF7CD75A9
BG_TEX_HID = 0xA67CB5DF


def parse_rcof_textures(rco_path):
    """Parse a Vita RCOF v0x110 resource container and return {id_hash: raw_bytes}."""
    with open(rco_path, "rb") as f:
        data = f.read()
    if data[:4] != b"RCOF":
        raise ValueError(f"Expected RCOF magic in {rco_path}")
    hdr = struct.unpack_from("<18I", data, 8)
    tree_off, tree_sz = hdr[0], hdr[1]
    idhash_off = hdr[4]
    str_off = hdr[6]
    file_off = hdr[16]

    def get_str(off):
        p = str_off + off
        return data[p:data.index(b"\x00", p)].decode("latin1")

    textures = {}
    pos = tree_off
    end = tree_off + tree_sz
    while pos + 28 <= end:
        tag_off, nattr = struct.unpack_from("<II", data, pos)
        tag = get_str(tag_off)
        apos = pos + 28
        hid = None
        fref = None
        for _ in range(nattr):
            aname_off, atype, aval, asize = struct.unpack_from("<4I", data, apos)
            aname = get_str(aname_off)
            if aname == "id" and atype == 11:
                hid = struct.unpack_from("<I", data, idhash_off + aval + 4)[0]
            elif aname == "src" and atype == 8:
                fref = (aval, asize)
            apos += 16
        if tag == "texture" and hid is not None and fref is not None:
            raw = data[file_off + fref[0]:file_off + fref[0] + fref[1]]
            if not raw.startswith(b"MIG."):
                raw = zlib.decompress(raw)
            textures[hid] = raw
        pos = apos
    return textures


def find_gim_chunks(gim_bytes):
    """Return (img_hdr_off, pal_hdr_off) for the 0x04 image and 0x05 palette chunks."""
    img_off = None
    pal_off = None

    def walk(start, end):
        nonlocal img_off, pal_off
        pos = start
        while pos + 16 <= end:
            ctype, _, cnext, cchild, cdata = struct.unpack_from("<HHIII", gim_bytes, pos)
            if cnext == 0:
                break
            if ctype in (0x02, 0x03):
                walk(pos + cchild, pos + cnext)
            elif ctype == 0x04:
                img_off = pos + cdata
            elif ctype == 0x05:
                pal_off = pos + cdata
            pos += cnext

    if not gim_bytes.startswith(b"MIG."):
        raise ValueError("Invalid GIM header (expected MIG.)")
    walk(16, len(gim_bytes))
    return img_off, pal_off


def decode_gim_rgba(gim_bytes):
    """Decode a linear 8-bit paletted GIM (INDEX8 + RGBA8888 palette) into RGBA PIL Image."""
    img_off, pal_off = find_gim_chunks(gim_bytes)
    if img_off is None or pal_off is None:
        raise ValueError("GIM missing image or palette chunk")

    ihdr = struct.unpack_from("<HHHHHHHHHHHHIIII", gim_bytes, img_off)
    fmt, order, width, height, bpp, pitch_align = ihdr[2], ihdr[3], ihdr[4], ihdr[5], ihdr[6], ihdr[7]
    pix_s, pix_e = ihdr[13], ihdr[14]
    if fmt != GIM_FMT_INDEX8 or order != 0 or bpp != 8:
        raise ValueError(f"Unsupported GIM format={fmt} order={order} bpp={bpp}")

    phdr = struct.unpack_from("<HHHHHHHHHHHHIIII", gim_bytes, pal_off)
    pfmt, ppix_s, ppix_e = phdr[2], phdr[13], phdr[14]
    if pfmt != GIM_FMT_RGBA8888:
        raise ValueError(f"Unsupported GIM palette format={pfmt}")

    stride = (((width * bpp + 7) // 8 + pitch_align - 1) // pitch_align) * pitch_align
    pix_data = gim_bytes[img_off + pix_s:img_off + pix_e]
    pal_raw = gim_bytes[pal_off + ppix_s:pal_off + ppix_e]
    palette = np.frombuffer(pal_raw, dtype=np.uint8).reshape(-1, 4)

    indices = np.frombuffer(pix_data, dtype=np.uint8)[:height * stride].reshape(height, stride)[:, :width]
    rgba = palette[indices]
    return Image.fromarray(rgba, "RGBA")


def quantize_256(img, keep_alpha=True):
    """Quantize an image to 8-bit indexed (256 colors), preserving tRNS when keep_alpha=True."""
    rgba = img.convert("RGBA")
    if features.check("libimagequant"):
        # Pillow's LIBIMAGEQUANT path expects RGBA input for accurate perceptual quantization.
        quant = rgba.quantize(colors=256, method=Image.Quantize.LIBIMAGEQUANT)
    elif keep_alpha:
        quant = rgba.quantize(colors=256, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.FLOYDSTEINBERG)
    else:
        rgb = rgba.convert("RGB")
        pal = rgb.quantize(colors=256, method=Image.Quantize.MAXCOVERAGE, dither=Image.Dither.NONE)
        quant = rgb.quantize(palette=pal, dither=Image.Dither.FLOYDSTEINBERG)

    if not keep_alpha:
        pal_rgb = quant.getpalette()[:768]
        opaque = Image.frombytes("P", quant.size, quant.tobytes())
        opaque.putpalette(pal_rgb)
        return opaque
    return quant


def pack_indexed_gim_from_template(template_gim, src_png_path, dst_gim_path):
    """Convert a PNG into an 8-bit paletted GIM matching the exact Sony template layout."""
    data = bytearray(template_gim)
    img_off, pal_off = find_gim_chunks(data)
    if img_off is None or pal_off is None:
        raise ValueError("Template GIM missing image or palette chunk")

    ihdr = struct.unpack_from("<HHHHHHHHHHHHIIII", data, img_off)
    fmt, order, width, height, bpp, pitch_align = ihdr[2], ihdr[3], ihdr[4], ihdr[5], ihdr[6], ihdr[7]
    pix_s, pix_e = ihdr[13], ihdr[14]
    if fmt != GIM_FMT_INDEX8 or order != 0 or bpp != 8:
        raise ValueError(f"Unexpected template GIM image format={fmt} order={order} bpp={bpp}")

    phdr = struct.unpack_from("<HHHHHHHHHHHHIIII", data, pal_off)
    pfmt, pal_w, ppix_s, ppix_e = phdr[2], phdr[4], phdr[13], phdr[14]
    if pfmt != GIM_FMT_RGBA8888 or pal_w != 256:
        raise ValueError(f"Unexpected template GIM palette format={pfmt} width={pal_w}")

    stride = ((width + pitch_align - 1) // pitch_align) * pitch_align
    if pix_e - pix_s < stride * height:
        raise ValueError("Template GIM pixel buffer smaller than stride * height")

    src = Image.open(src_png_path).convert("RGB")
    if src.size != (width, height):
        src = src.resize((width, height), Image.Resampling.LANCZOS)
    quant = quantize_256(src, keep_alpha=False)

    idx_arr = np.array(quant, dtype=np.uint8)
    if stride == width:
        pix_bytes = idx_arr.tobytes()
    else:
        padded = np.zeros((height, stride), dtype=np.uint8)
        padded[:, :width] = idx_arr
        pix_bytes = padded.tobytes()
    data[img_off + pix_s:img_off + pix_s + len(pix_bytes)] = pix_bytes

    pal_rgb = quant.getpalette() or []
    pal_rgba = bytearray(256 * 4)
    for i in range(256):
        base_rgb = i * 3
        base_rgba = i * 4
        if base_rgb + 2 < len(pal_rgb):
            pal_rgba[base_rgba] = pal_rgb[base_rgb]
            pal_rgba[base_rgba + 1] = pal_rgb[base_rgb + 1]
            pal_rgba[base_rgba + 2] = pal_rgb[base_rgb + 2]
        pal_rgba[base_rgba + 3] = 255
    if ppix_e - ppix_s < len(pal_rgba):
        raise ValueError("Template GIM palette buffer smaller than 1024 bytes")
    data[pal_off + ppix_s:pal_off + ppix_s + len(pal_rgba)] = pal_rgba

    with open(dst_gim_path, "wb") as f:
        f.write(data)


def convert_bg0_png(src_png_path, dst_png_path):
    """Convert LiveArea bg0 artwork into Vita-compliant 840x500 8-bit indexed PNG."""
    src = Image.open(src_png_path).convert("RGB")
    if src.size != (BG0_WIDTH, BG0_HEIGHT):
        src = src.resize((BG0_WIDTH, BG0_HEIGHT), Image.Resampling.LANCZOS)
    quant = quantize_256(src, keep_alpha=False)
    quant.save(dst_png_path, optimize=True)


def shift_green_to_vita_blue_rgba(r, g, b, a):
    """Shift NPXS10015 olive-green hues into PS Vita System Blue."""
    if a == 0:
        return (r, g, b, a)
    h, s, v = colorsys.rgb_to_hsv(r / 255.0, g / 255.0, b / 255.0)
    hd = h * 360.0

    if 52.0 <= hd <= 150.0:
        if s >= 0.22:
            t = (hd - 65.0) / 45.0
            new_hd = 212.0 + t * 12.0
            new_h = (new_hd % 360.0) / 360.0
            new_s = min(1.0, s * 0.96)
            new_v = min(1.0, v * 0.98)
            nr, ng, nb = colorsys.hsv_to_rgb(new_h, new_s, new_v)
            return (int(round(nr * 255)), int(round(ng * 255)), int(round(nb * 255)), a)
        new_h = 215.0 / 360.0
        new_s = s * 0.25
        nr, ng, nb = colorsys.hsv_to_rgb(new_h, new_s, v)
        return (int(round(nr * 255)), int(round(ng * 255)), int(round(nb * 255)), a)

    if 35.0 <= hd < 52.0 and s < 0.25:
        new_h = 215.0 / 360.0
        new_s = s * 0.22
        nr, ng, nb = colorsys.hsv_to_rgb(new_h, new_s, v)
        return (int(round(nr * 255)), int(round(ng * 255)), int(round(nb * 255)), a)

    return (r, g, b, a)


def load_recolored_png_rgba(src_path):
    """Recolor an 8-bit indexed PNG's PLTE chunk to Vita Blue in-memory and decode to RGBA array."""
    with open(src_path, "rb") as f:
        raw = f.read()
    assert raw[:8] == b"\x89PNG\r\n\x1a\n", f"Not a PNG: {src_path}"
    out = bytearray(raw[:8])
    pos = 8
    patched_plte = False
    while pos + 8 <= len(raw):
        clen, ctype = struct.unpack_from(">I4s", raw, pos)
        cdata = raw[pos + 8:pos + 8 + clen]
        ccrc = raw[pos + 8 + clen:pos + 12 + clen]
        pos += 12 + clen
        if ctype == b"PLTE":
            new_plte = bytearray(len(cdata))
            for i in range(0, len(cdata), 3):
                nr, ng, nb, _ = shift_green_to_vita_blue_rgba(cdata[i], cdata[i + 1], cdata[i + 2], 255)
                new_plte[i] = nr
                new_plte[i + 1] = ng
                new_plte[i + 2] = nb
            crc_val = zlib.crc32(ctype + bytes(new_plte)) & 0xFFFFFFFF
            out.extend(struct.pack(">I", len(new_plte)))
            out.extend(ctype)
            out.extend(new_plte)
            out.extend(struct.pack(">I", crc_val))
            patched_plte = True
        else:
            out.extend(struct.pack(">I", clen))
            out.extend(ctype)
            out.extend(cdata)
            out.extend(ccrc)
    assert patched_plte, f"No PLTE chunk found in {src_path}"
    return np.array(Image.open(io.BytesIO(out)).convert("RGBA"), dtype=np.float64)


def _disc_poly_design(u_arr, v_arr):
    """Degree-4 2D polynomial basis matching the NPXS10015 bubble radial shading."""
    return np.column_stack([
        np.ones_like(u_arr), u_arr, v_arr,
        u_arr ** 2, u_arr * v_arr, v_arr ** 2,
        u_arr ** 3, (u_arr ** 2) * v_arr, u_arr * (v_arr ** 2), v_arr ** 3,
        u_arr ** 4, (u_arr ** 3) * v_arr, (u_arr ** 2) * (v_arr ** 2), u_arr * (v_arr ** 3), v_arr ** 4,
    ])


def fit_icon0_blue_disc(icon0_blue_rgba):
    """Fit the smooth Vita-blue circular background gradient from unobstructed icon0 pixels."""
    yy, xx = np.mgrid[0:ICON0_SIZE, 0:ICON0_SIZE]
    rr = np.hypot(xx - ICON0_CENTER, yy - ICON0_CENTER)
    bg_mask = (rr <= ICON0_INNER_RADIUS) & ((yy < 24) | (yy > 103) | (xx < 14) | (xx > 113))
    u = (xx - ICON0_CENTER) / ICON0_RADIUS
    v = (yy - ICON0_CENTER) / ICON0_RADIUS
    x_fit = _disc_poly_design(u[bg_mask], v[bg_mask])
    return [np.linalg.lstsq(x_fit, icon0_blue_rgba[:, :, ch][bg_mask], rcond=None)[0] for ch in range(3)]


def eval_blue_disc(poly_coefs, u_grid, v_grid):
    """Evaluate the fitted Vita-blue bubble gradient on normalized (u, v) coordinates."""
    design = _disc_poly_design(u_grid.ravel(), v_grid.ravel())
    out = np.zeros(u_grid.shape + (3,), dtype=np.float64)
    for ch in range(3):
        out[:, :, ch] = np.clip((design @ poly_coefs[ch]).reshape(u_grid.shape), 0.0, 255.0)
    return out


def alpha_composite_clipped(dst_img, src_img, dest_x, dest_y):
    """Alpha-composite src_img onto dst_img at (dest_x, dest_y), clipping cleanly if negative."""
    sx0 = max(0, -dest_x)
    sy0 = max(0, -dest_y)
    dx0 = max(0, dest_x)
    dy0 = max(0, dest_y)
    cw = min(dst_img.width - dx0, src_img.width - sx0)
    ch = min(dst_img.height - dy0, src_img.height - sy0)
    if cw > 0 and ch > 0:
        dst_img.alpha_composite(src_img, (dx0, dy0), (sx0, sy0, sx0 + cw, sy0 + ch))


def build_controller_icon0(icon0_blue_rgba, poly_coefs, ctrl_img, dst_png_path):
    """Bake the NPXS10015 game controller GIM onto the Vita-blue icon0 bubble."""
    yy, xx = np.mgrid[0:ICON0_SIZE, 0:ICON0_SIZE]
    rr = np.hypot(xx - ICON0_CENTER, yy - ICON0_CENTER)
    u = (xx - ICON0_CENTER) / ICON0_RADIUS
    v = (yy - ICON0_CENTER) / ICON0_RADIUS

    disc_rgba = icon0_blue_rgba.copy()
    inside = rr <= ICON0_INNER_RADIUS
    disc_rgba[inside, :3] = eval_blue_disc(poly_coefs, u, v)[inside]
    disc_rgba[inside, 3] = 255.0

    scaled_sz = int(round(ctrl_img.width * ICON0_CTRL_SCALE))
    ctrl_scaled = ctrl_img.resize((scaled_sz, scaled_sz), Image.Resampling.LANCZOS)

    comp = Image.fromarray(np.clip(disc_rgba, 0, 255).astype(np.uint8), "RGBA")
    alpha_composite_clipped(
        comp,
        ctrl_scaled,
        (ICON0_SIZE - scaled_sz) // 2,
        (ICON0_SIZE - scaled_sz) // 2 + ICON0_CTRL_Y_OFFSET,
    )

    arr = np.array(comp, dtype=np.float64)
    arr[~inside] = icon0_blue_rgba[~inside]
    quant = quantize_256(Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8), "RGBA"), keep_alpha=True)
    quant.save(dst_png_path, optimize=True)


def build_controller_gate(gate_blue_rgba, poly_coefs, ctrl_img, dst_png_path):
    """Bake the NPXS10015 game controller GIM onto the Vita-blue LiveArea Start gate."""
    gy, gx = np.mgrid[0:GATE_HEIGHT, 0:GATE_WIDTH].astype(np.float64)
    dist = np.hypot(gx - GATE_CIRCLE_CX, gy - GATE_CIRCLE_CY)

    grey_col = gate_blue_rgba[:, :GATE_BACKDROP_SAMPLE_COLS, :].mean(axis=1)
    grey_bg = np.broadcast_to(grey_col[:, None, :], (GATE_HEIGHT, GATE_WIDTH, 4))

    circle_rgb = eval_blue_disc(
        poly_coefs,
        (gx - GATE_CIRCLE_CX) / GATE_CIRCLE_R,
        (gy - GATE_CIRCLE_CY) / GATE_CIRCLE_R,
    )
    circle_rgba = np.concatenate([circle_rgb, np.full((GATE_HEIGHT, GATE_WIDTH, 1), 255.0)], axis=-1)
    circle_img = Image.fromarray(np.clip(circle_rgba, 0, 255).astype(np.uint8), "RGBA")

    scaled_sz = int(round(ctrl_img.width * GATE_CTRL_SCALE))
    ctrl_scaled = ctrl_img.resize((scaled_sz, scaled_sz), Image.Resampling.LANCZOS)
    alpha_composite_clipped(
        circle_img,
        ctrl_scaled,
        int(round(GATE_CIRCLE_CX - scaled_sz / 2.0)),
        int(round(GATE_CTRL_CY - scaled_sz / 2.0)),
    )
    circle_arr = np.array(circle_img, dtype=np.float64)[:, :, :3]

    a_src = np.clip(0.5 + (GATE_CIRCLE_R - dist) / 1.1, 0.0, 1.0)
    a_dst = grey_bg[:, :, 3] / 255.0
    a_out = a_src + a_dst * (1.0 - a_src)
    rgb_out = (
        circle_arr * a_src[:, :, None]
        + grey_bg[:, :, :3] * (a_dst * (1.0 - a_src))[:, :, None]
    ) / np.maximum(a_out[:, :, None], 1e-6)

    gate_rgba = np.concatenate(
        [np.clip(rgb_out, 0, 255), np.clip(a_out * 255.0, 0, 255)[:, :, None]],
        axis=-1,
    ).astype(np.uint8)
    quant = quantize_256(Image.fromarray(gate_rgba, "RGBA"), keep_alpha=True)
    quant.save(dst_png_path, optimize=True)


def write_livearea_template(dst_xml):
    xml = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<livearea style="a1" format-ver="01.00" content-rev="4">\n'
        '\t<livearea-background>\n'
        '\t\t<image>bg0.png</image>\n'
        '\t</livearea-background>\n'
        '\t<title color="#5ca8e6ff"/>\n'
        '\t<gate>\n'
        '\t\t<startup-image>default_gate.png</startup-image>\n'
        '\t</gate>\n'
        '</livearea>\n'
    )
    with open(dst_xml, "w", encoding="utf-8") as f:
        f.write(xml)


def main():
    if len(sys.argv) < 3:
        sys.exit("Usage: gen_assets.py <src_resource_dir> <out_resource_dir> [fw_dir]")

    src_res = sys.argv[1]
    out_res = sys.argv[2]
    fw_dir = sys.argv[3] if len(sys.argv) > 3 else os.environ.get("FW_DIR", "")
    if not fw_dir or not os.path.isdir(fw_dir):
        sys.exit("FW_DIR is not set or does not exist (point FW_DIR to an extracted 3.65-CEX dump)")

    fs_root = os.path.join(fw_dir, "fs")
    settings_main_rco = os.path.join(fs_root, "vs0/app/NPXS10015/system_settings_main.rco")
    settings_plug_rco = os.path.join(fs_root, "vs0/app/NPXS10015/system_settings_plugin.rco")
    common_res_rco = os.path.join(fs_root, "vs0/data/external/common/common_resource.rco")
    settings_sys_dir = os.path.join(fs_root, "vs0/app/NPXS10015/sce_sys")

    tex_dir = os.path.join(out_res, "texture")
    la_dir = os.path.join(out_res, "livearea")
    os.makedirs(tex_dir, exist_ok=True)
    os.makedirs(la_dir, exist_ok=True)

    main_tex = parse_rcof_textures(settings_main_rco)
    plug_tex = parse_rcof_textures(settings_plug_rco)
    comm_tex = parse_rcof_textures(common_res_rco)

    pack_indexed_gim_from_template(
        main_tex[BG_TEX_HID],
        os.path.join(src_res, "tex_bg.png"),
        os.path.join(tex_dir, "tex_bg.gim"),
    )

    direct_gims = [
        (main_tex, 0x69CB3790, "tex_header_line.gim"),
        (main_tex, 0xC0F44E0C, "tex_bottom_bar.gim"),
        (main_tex, 0x29B91F26, "tex_row_bg.gim"),
        (main_tex, 0xD0A272A1, "tex_row_glow.gim"),
        (main_tex, 0xBBDA2AAB, "tex_sep_line.gim"),
        (plug_tex, 0x7D17AB35, "tex_icon_manage.gim"),
        (plug_tex, CTRL_ICON_HID, "tex_icon_start.gim"),
        (comm_tex, 0x1845D10D, "tex_arrow.gim"),
        (comm_tex, 0x3E7E52E9, "tex_popup_check.gim"),
        (comm_tex, 0x7C11E410, "tex_popup_glow.gim"),
    ]
    for table, hid, fname in direct_gims:
        with open(os.path.join(tex_dir, fname), "wb") as f:
            f.write(table[hid])

    ctrl_img = decode_gim_rgba(plug_tex[CTRL_ICON_HID])
    icon0_blue_rgba = load_recolored_png_rgba(os.path.join(settings_sys_dir, "icon0.png"))
    gate_blue_rgba = load_recolored_png_rgba(os.path.join(settings_sys_dir, "livearea/contents/default_gate.png"))
    poly_coefs = fit_icon0_blue_disc(icon0_blue_rgba)

    build_controller_icon0(icon0_blue_rgba, poly_coefs, ctrl_img, os.path.join(la_dir, "icon0.png"))
    convert_bg0_png(os.path.join(src_res, "bg0.png"), os.path.join(la_dir, "bg0.png"))
    build_controller_gate(gate_blue_rgba, poly_coefs, ctrl_img, os.path.join(la_dir, "default_gate.png"))

    write_livearea_template(os.path.join(la_dir, "template.xml"))
    shutil.copyfile(
        os.path.join(src_res, "gameos_plugin.xml"),
        os.path.join(out_res, "gameos_plugin.xml"),
    )
    print(f"Generated GameOS UI and LiveArea assets in {out_res}")


if __name__ == "__main__":
    main()
