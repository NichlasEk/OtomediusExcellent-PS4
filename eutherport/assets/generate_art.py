#!/usr/bin/env python3
"""
Generate 100% original neon space-arcade artwork for Otomedius-EutherPort (EPRT00061)
and the installed game Otomedius Excellent PS4 (OTMD00001).
Outputs 24-bit RGB PNGs (icon0, pic1, art), JPEG (bg.jpg), and 192x192 raw BGRA.
"""
import math
import pathlib
import random
from PIL import Image, ImageDraw, ImageFilter, ImageFont

OUT_DIR = pathlib.Path(__file__).resolve().parent


def load_font(size: int, bold: bool = True):
    candidates = [
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf" if bold else "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf" if bold else "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/noto/NotoSans-Bold.ttf",
        "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
    ]
    for c in candidates:
        if pathlib.Path(c).exists():
            return ImageFont.truetype(c, size)
    return ImageFont.load_default()


def make_space_backdrop(w: int, h: int, seed: int = 42) -> Image.Image:
    rng = random.Random(seed)
    img = Image.new("RGB", (w, h))
    px = img.load()
    # Deep cosmic violet-indigo -> magenta horizon gradient
    for y in range(h):
        t = y / max(1, h - 1)
        r = int(10 + 48 * (t ** 1.7) + 28 * math.exp(-((t - 0.62) / 0.18) ** 2))
        g = int(10 + 20 * (t ** 1.4) + 32 * math.exp(-((t - 0.58) / 0.22) ** 2))
        b = int(34 + 72 * (1.0 - abs(t - 0.48)) + 30 * math.exp(-((t - 0.62) / 0.20) ** 2))
        row_col = (min(255, r), min(255, g), min(255, b))
        for x in range(w):
            px[x, y] = row_col

    glow = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    gd = ImageDraw.Draw(glow)

    # Twin orbital neon rings
    cx, cy = int(w * 0.50), int(h * 0.46)
    rad1 = int(min(w, h) * 0.34)
    rad2 = int(min(w, h) * 0.42)
    gd.ellipse((cx - rad1, cy - rad1, cx + rad1, cy + rad1), outline=(0, 235, 255, 190), width=max(3, w // 220))
    gd.ellipse((cx - rad2, cy - rad2, cx + rad2, cy + rad2), outline=(255, 55, 185, 150), width=max(2, w // 320))

    # Radiant nebula core
    for rad, col in [
        (int(min(w, h) * 0.32), (255, 45, 165, 55)),
        (int(min(w, h) * 0.22), (0, 220, 255, 65)),
        (int(min(w, h) * 0.12), (255, 240, 255, 90)),
    ]:
        gd.ellipse((cx - rad, cy - rad, cx + rad, cy + rad), fill=col)

    glow = glow.filter(ImageFilter.GaussianBlur(radius=max(6, w // 80)))
    img = Image.alpha_composite(img.convert("RGBA"), glow)

    # Crisp perspective arcade grid at bottom
    ov = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    od = ImageDraw.Draw(ov)
    hy = int(h * 0.68)
    for i in range(1, 14):
        frac = (i / 13.0) ** 1.85
        y = hy + int((h - hy) * frac)
        alpha = int(45 + 115 * frac)
        od.line([(0, y), (w, y)], fill=(0, 220, 255, alpha), width=max(1, w // 960))
    for i in range(-12, 13):
        x0 = w // 2 + i * (w // 28)
        x1 = w // 2 + i * (w // 7)
        od.line([(x0, hy), (x1, h)], fill=(255, 60, 190, 95), width=max(1, w // 960))

    # Starfield
    star_count = max(120, (w * h) // 5500)
    for _ in range(star_count):
        sx = rng.randrange(0, w)
        sy = rng.randrange(0, int(h * 0.72))
        sr = rng.choice((1, 1, 1, 2, 2, 3)) if w > 600 else rng.choice((1, 1, 2))
        sc = rng.choice([
            (255, 255, 255, 230),
            (160, 245, 255, 220),
            (255, 175, 235, 210),
            (255, 235, 150, 200),
        ])
        od.ellipse((sx - sr, sy - sr, sx + sr, sy + sr), fill=sc)

    # Stylized twin-wing starfighter silhouette + plasma trails
    fx, fy = int(w * 0.50), int(h * 0.44)
    sc = min(w, h) / 512.0
    # Plasma trails
    for dy, col in [(-18, (0, 240, 255, 175)), (0, (255, 255, 255, 220)), (18, (255, 65, 190, 175))]:
        od.line([(int(fx - 260 * sc), int(fy + dy * sc)), (int(fx - 20 * sc), int(fy + dy * 0.35 * sc))],
                fill=col, width=max(2, int(6 * sc)))
    # Fighter hull polygon (sleek right-pointing arcade starfighter)
    hull = [
        (fx + int(115 * sc), fy),
        (fx + int(15 * sc), fy - int(26 * sc)),
        (fx - int(55 * sc), fy - int(82 * sc)),
        (fx - int(85 * sc), fy - int(72 * sc)),
        (fx - int(35 * sc), fy - int(18 * sc)),
        (fx - int(95 * sc), fy - int(12 * sc)),
        (fx - int(75 * sc), fy),
        (fx - int(95 * sc), fy + int(12 * sc)),
        (fx - int(35 * sc), fy + int(18 * sc)),
        (fx - int(85 * sc), fy + int(72 * sc)),
        (fx - int(55 * sc), fy + int(82 * sc)),
        (fx + int(15 * sc), fy + int(26 * sc)),
    ]
    od.polygon(hull, fill=(242, 248, 255, 255), outline=(0, 230, 255, 255))
    # Cockpit visor
    cockpit = [
        (fx + int(58 * sc), fy),
        (fx + int(12 * sc), fy - int(11 * sc)),
        (fx - int(12 * sc), fy),
        (fx + int(12 * sc), fy + int(11 * sc)),
    ]
    od.polygon(cockpit, fill=(255, 50, 175, 255))
    # Twin wing option pods
    for py_off in (-105, 105):
        px_c = fx - int(25 * sc)
        py_c = fy + int(py_off * sc)
        r_pod = int(14 * sc)
        od.ellipse((px_c - r_pod, py_c - r_pod, px_c + r_pod, py_c + r_pod),
                   fill=(255, 195, 65, 255), outline=(255, 255, 255, 240), width=max(1, int(3 * sc)))

    img = Image.alpha_composite(img, ov)
    return img.convert("RGB")


def draw_centered_text(draw, xy, text, font, fill, shadow=(10, 8, 28)):
    bbox = draw.textbbox((0, 0), text, font=font)
    tw = bbox[2] - bbox[0]
    th = bbox[3] - bbox[1]
    x = xy[0] - tw // 2
    y = xy[1] - th // 2
    draw.text((x + 3, y + 3), text, font=font, fill=shadow)
    draw.text((x, y), text, font=font, fill=fill)


def make_icon(title_top: str, title_bot: str, badge: str, out_path: pathlib.Path, seed: int):
    img = make_space_backdrop(512, 512, seed=seed)
    d = ImageDraw.Draw(img)
    # Neon frame
    d.rectangle((10, 10, 501, 501), outline=(0, 235, 255), width=4)
    d.rectangle((18, 18, 493, 493), outline=(255, 60, 185), width=2)
    draw_centered_text(d, (256, 62), title_top, load_font(42, True), (255, 255, 255))
    draw_centered_text(d, (256, 422), title_bot, load_font(34, True), (0, 242, 255))
    draw_centered_text(d, (256, 466), badge, load_font(20, True), (255, 195, 95))
    img.save(out_path, "PNG")
    print(f"Wrote {out_path} ({img.size}, {img.mode})")
    return img


def make_pic1(is_installer: bool, out_path: pathlib.Path, seed: int):
    img = make_space_backdrop(1920, 1080, seed=seed).convert("RGBA")
    ov = Image.new("RGBA", (1920, 1080), (0, 0, 0, 0))
    d = ImageDraw.Draw(ov)

    # Top title banner
    title = "OTOMEDIUS-EUTHERPORT" if is_installer else "OTOMEDIUS EXCELLENT"
    sub = "PS4 ZERO-COPYRIGHT INSTALLER · EPRT00061" if is_installer else "PS4 NATIVE RECOMPILATION · OTMD00001"
    draw_centered_text(d, (960, 118), title, load_font(78, True), (255, 255, 255, 255), (15, 8, 36, 220))
    draw_centered_text(d, (960, 184), sub, load_font(30, True), (0, 240, 255, 245), (15, 8, 36, 200))

    # Bottom glass panel with DualShock 4 controls or installer steps
    panel = (160, 790, 1760, 1015)
    d.rounded_rectangle(panel, radius=22, fill=(12, 12, 34, 195), outline=(0, 225, 255, 190), width=3)

    if is_installer:
        head_f = load_font(28, True)
        body_f = load_font(24, False)
        d.text((210, 818), "EUTHERPORT LOCAL BUILD PIPELINE", font=head_f, fill=(255, 185, 90, 255))
        lines = [
            "1. Open the LAN URL shown on TV in a PC browser (Firefox / Chrome / Edge).",
            "2. Select your original Xbox 360 ISO or extracted game folder — built 100% locally in WebAssembly.",
            "3. Press TRIANGLE on DualShock 4 to toggle music. Install EutherPort-Otomedius.pkg when complete.",
        ]
        for idx, line in enumerate(lines):
            d.text((210, 868 + idx * 42), line, font=body_f, fill=(235, 244, 255, 240))
    else:
        head_f = load_font(28, True)
        key_f = load_font(24, True)
        val_f = load_font(24, False)
        d.text((210, 816), "DUALSHOCK 4 CONTROLS", font=head_f, fill=(255, 185, 90, 255))
        controls = [
            ("Left Stick / D-Pad", "Move Fighter"),
            ("Cross (X)", "Main Shot / Confirm"),
            ("Circle (O)", "Missile / Cancel"),
            ("Square ([] )", "Power-Up / D-Burst"),
            ("Triangle (/\\)", "Weapon / Speed"),
            ("L1 / R1", "Option Formation"),
            ("OPTIONS", "Pause / Menu"),
            ("Touchpad / SHARE", "Back / HUD"),
        ]
        for i, (k, v) in enumerate(controls):
            col = i % 2
            row = i // 2
            x = 210 + col * 760
            y = 862 + row * 36
            d.text((x, y), k, font=key_f, fill=(0, 240, 255, 255))
            d.text((x + 280, y), v, font=val_f, fill=(240, 245, 255, 240))

    final = Image.alpha_composite(img, ov).convert("RGB")
    final.save(out_path, "PNG")
    print(f"Wrote {out_path} ({final.size}, {final.mode})")


def main():
    game_icon = make_icon("OTOMEDIUS", "EXCELLENT", "PS4 RECOMP · OTMD00001", OUT_DIR / "icon0.png", seed=101)
    inst_icon = make_icon("OTOMEDIUS", "EUTHERPORT", "INSTALLER · EPRT00061", OUT_DIR / "icon0-installer.png", seed=202)
    make_pic1(False, OUT_DIR / "pic1.png", seed=101)
    make_pic1(True, OUT_DIR / "pic1-installer.png", seed=202)

    # Browser cover art + clean full-HD backdrop
    inst_icon.save(OUT_DIR / "art.png", "PNG")
    bg = make_space_backdrop(1920, 1080, seed=202)
    bg.save(OUT_DIR / "bg.jpg", "JPEG", quality=88)
    print(f"Wrote {OUT_DIR / 'bg.jpg'}")

    # 192x192 raw BGRA for PS4 cracktro UI
    small = inst_icon.resize((192, 192), Image.Resampling.LANCZOS).convert("RGBA")
    r, g, b, a = small.split()
    bgra = Image.merge("RGBA", (b, g, r, a)).tobytes()
    (OUT_DIR / "installer-art.bgra").write_bytes(bgra)
    print(f"Wrote {OUT_DIR / 'installer-art.bgra'} ({len(bgra):,} bytes)")


if __name__ == "__main__":
    main()
