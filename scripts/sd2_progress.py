#!/usr/bin/env python3
"""Draws the progress bar of the Splashdown port and fills the list in the README.

Reads port/splashdown2/progress.json, writes assets/sd2-progress.svg and replaces the text between
<!-- progress:start --> and <!-- progress:end --> in README.md. The total is the plain average of the parts."""
import json, pathlib, re

root = pathlib.Path(__file__).resolve().parent.parent
data = json.loads((root / "port/splashdown2/progress.json").read_text(encoding="utf-8"))
parts = data["parts"]
total = round(sum(p["percent"] for p in parts) / len(parts))

W, H, PAD, SEG = 820, 150, 24, 40
bar_w = W - 2 * PAD
seg_w = bar_w / SEG
lit = round(SEG * total / 100)
cells = []
for i in range(SEG):
    x = PAD + i * seg_w
    if i < lit:
        t = i / max(SEG - 1, 1)
        r, g, b = int(20 + 20 * t), int(120 + 90 * t), int(200 + 45 * t)
        fill = f"rgb({r},{g},{b})"
    else:
        fill = "#1d2733"
    cells.append(f'<rect x="{x + 1.5:.1f}" y="74" width="{seg_w - 3:.1f}" height="30" rx="2" fill="{fill}"/>')
svg = f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" width="{W}" height="{H}" role="img" aria-label="{data["title"].title()}: {total}%">
<rect width="{W}" height="{H}" rx="6" fill="#0d141c"/>
<rect width="150" height="6" fill="#29b6f6"/>
<g font-family="Segoe UI, Helvetica, Arial, sans-serif" font-weight="700">
<text x="{PAD}" y="50" font-size="22" letter-spacing="4" fill="#e8eef4">{data["title"]}</text>
<text x="{W - PAD}" y="50" font-size="22" text-anchor="end" fill="#4fc3f7">{total}%</text>
<text x="{PAD}" y="130" font-size="11" letter-spacing="2" fill="#6f8296">{data["caption"]}</text>
</g>
<rect x="{PAD - 4}" y="68" width="{bar_w + 8}" height="42" rx="6" fill="none" stroke="#2a3948" stroke-width="2"/>
{chr(10).join(cells)}
</svg>
'''
(root / "assets/sd2-progress.svg").write_text(svg, encoding="utf-8", newline="\n")

def bar(p):
    n = round(p / 10)
    return "█" * n + "░" * (10 - n)

# A list, not a table: a table with the long texts gets columns one letter wide on a narrow page.
rows = [f"**Total: {total}%** `{bar(total)}` (plain average of the parts below)", ""]
rows += [f'- **{p["name"]}: {p["percent"]}%** `{bar(p["percent"])}`<br>{p["state"]}' for p in parts]
readme = root / "README.md"
text = readme.read_text(encoding="utf-8")
text = re.sub(r"(<!-- progress:start -->).*?(<!-- progress:end -->)", lambda m: m.group(1) + "\n" + "\n".join(rows) + "\n" + m.group(2), text, flags=re.S)
readme.write_text(text, encoding="utf-8", newline="\n")
print(f"total {total}%")
