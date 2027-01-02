#!/usr/bin/env python3
"""Audit generated round-2 Blood presets and semantic folder-icon contrast.

Pure standard library. Parses the generated wb_core/theme_round2.blood token table
(the actual source consumed by WinBlood) and the six folder icon colours in the
Files painter. Exits non-zero on any role/contrast failure.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def lum(rgb: tuple[int, int, int]) -> float:
    def ch(v: int) -> float:
        c = v / 255.0
        return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
    r, g, b = (ch(v) for v in rgb)
    return 0.2126 * r + 0.7152 * g + 0.0722 * b


def contrast(a: tuple[int, int, int], b: tuple[int, int, int]) -> float:
    la, lb = lum(a) + 0.05, lum(b) + 0.05
    return la / lb if la >= lb else lb / la


def rgb(hexstr: str) -> tuple[int, int, int]:
    v = int(hexstr, 16)
    return ((v >> 16) & 255, (v >> 8) & 255, v & 255)


def parse_presets(path: Path) -> dict[str, dict[str, int]]:
    text = path.read_text(encoding='utf-8')
    presets: dict[str, dict[str, int]] = {}
    for m in re.finditer(r'if name == "([^"]+)" \{\s*return ThemeTokens \{(.*?)\n\s*\}\s*\}', text, re.S):
        name, body = m.group(1), m.group(2)
        fields: dict[str, int] = {}
        for fm in re.finditer(r'(\w+):\s*(0x[0-9A-Fa-f]{6}|\d+)', body):
            fields[fm.group(1)] = int(fm.group(2), 0)
        if re.search(r'role_tokens:\s*true', body):
            presets[name] = fields
    return presets


def main() -> int:
    presets = parse_presets(ROOT / 'wb_core' / 'theme_round2.blood')
    expected = {'CrimsonCarbon','CrimsonCarbonLight','RoyalAmethyst','RoyalAmethystLight','GammaBlue','GammaBlueLight','EmeraldCircuit','EmeraldCircuitLight','SolarAmber','SolarAmberLight'}
    failures: list[str] = []
    if set(presets) != expected:
        failures.append(f'preset set mismatch: missing {expected-set(presets)}, extra {set(presets)-expected}')
    def hx(f: dict[str, int], k: str) -> str:
        return f'{f[k]:06X}'
    surfaces = ('bg_rgb','surface_rgb','surface2_rgb','raised_rgb','selection_rgb')
    checked = 0
    for name, f in sorted(presets.items()):
        def chk(label: str, fg: str, bgs: tuple[str, ...], minimum: float) -> None:
            nonlocal checked
            for bg in bgs:
                checked += 1
                r = contrast(rgb(hx(f, fg)), rgb(hx(f, bg)))
                if r + 1e-9 < minimum:
                    failures.append(f'{name}: {label} {fg}/{bg} = {r:.2f} < {minimum}')
        chk('text', 'text_rgb', surfaces, 7.0)
        chk('muted', 'muted_rgb', surfaces, 4.5)
        chk('accent ink', 'accent_ink_rgb', surfaces, 4.5)
        chk('on accent', 'on_accent_rgb', ('accent_rgb','accent_hover_rgb','accent_pressed_rgb'), 4.5)
        chk('control border', 'border_control_rgb', ('bg_rgb','surface_rgb','surface2_rgb'), 3.0)
        chk('focus', 'focus_rgb', surfaces, 3.0)
        chk('selection rail', 'selection_rail_rgb', ('selection_rgb','surface2_rgb'), 3.0)
        chk('accent fill boundary', 'accent_rgb', ('bg_rgb','surface_rgb','surface2_rgb'), 3.0)
        chk('border subtle', 'border_subtle_rgb', ('surface2_rgb',), 1.3)
        for prefix, bg in (('ok','ok_bg_rgb'),('warn','warn_bg_rgb'),('err','err_bg_rgb')):
            chk(prefix, f'{prefix}_rgb', surfaces + (bg,), 4.5)
            chk(prefix + ' text', 'text_rgb', (bg,), 7.0)
        if not (f['radius_panel_px'] == 10 and f['radius_window_px'] == 12 and f['corner_radius'] == 8):
            failures.append(f'{name}: shape radii are not 8/10/12: {f["corner_radius"]}/{f["radius_panel_px"]}/{f["radius_window_px"]}')
    if presets.get('CrimsonCarbon', {}).get('accent_rgb') != 0xDC1F3A:
        failures.append('CrimsonCarbon accent is not #DC1F3A')
    if presets.get('CrimsonCarbonLight', {}).get('accent_rgb') != 0xDC1F3A:
        failures.append('CrimsonCarbonLight accent is not #DC1F3A')
    print(f'Blood preset role audit: {len(presets)} presets, {checked} contrast checks')

    # Semantic special-folder colours from the Files painter (first six dark, next six light).
    src = (ROOT / 'wb_files' / 'c' / 'files_win32.c').read_text(encoding='utf-8')
    m = re.search(r'static COLORREF fm_special_color\(uint8_t kind\) \{(.*?)\n\}', src, re.S)
    if not m:
        failures.append('could not locate fm_special_color in Files painter')
        colours_dark: list[tuple[int, tuple[int, int, int]]] = []
        colours_light: list[tuple[int, tuple[int, int, int]]] = []
    else:
        hits = [(int(k), (int(r), int(g), int(b))) for k, r, g, b in re.findall(r'case (\d): return RGB\((\d+),(\d+),(\d+)\);', m.group(1))]
        if len(hits) != 12:
            failures.append(f'expected 12 semantic folder colour entries, found {len(hits)}')
        colours_dark, colours_light = hits[:6], hits[6:]
    names = {1:'Desktop',2:'Downloads',3:'Documents',4:'Pictures',5:'Music',6:'Videos'}
    dark_presets = [f for n, f in presets.items() if not n.endswith('Light')]
    light_presets = [f for n, f in presets.items() if n.endswith('Light')]
    worst_dark, worst_light = 100.0, 100.0
    for kind, col in colours_dark:
        for f in dark_presets:
            for sk in ('bg_rgb','surface_rgb','surface2_rgb','raised_rgb'):
                worst_dark = min(worst_dark, contrast(col, rgb(hx(f, sk))))
    for kind, col in colours_light:
        for f in light_presets:
            for sk in ('bg_rgb','surface_rgb','surface2_rgb','raised_rgb'):
                worst_light = min(worst_light, contrast(col, rgb(hx(f, sk))))
    if worst_dark + 1e-9 < 3.0 or worst_light + 1e-9 < 3.0:
        failures.append(f'folder icon minimum contrast below 3.0: dark {worst_dark:.2f}, light {worst_light:.2f}')
    print(f'Semantic folder icons: {len(colours_dark)} dark + {len(colours_light)} light colours; min contrast across all presets: dark {worst_dark:.2f}:1, light {worst_light:.2f}:1 (target >=3.0)')
    if len(colours_dark) == 6:
        print('  kinds:', ', '.join(names[k] for k, _ in colours_dark))
    if failures:
        print('FAILURES:')
        for f in failures:
            print(' -', f)
        return 1
    print('PASS: Blood role table + semantic folder-icon contrast across all ten variants')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
