"""Format registered Atlas captures for offline review without drawing geometry."""

import os
import re
from base64 import b64encode
from html import escape

_STYLE = """
:root {color-scheme:dark; font:16px/1.5 system-ui,sans-serif; background:#10161c; color:#eef4f6}
body {max-width:1240px; margin:2rem auto; padding:0 3vw; overflow-wrap:anywhere}
header, section {margin-bottom:2rem}
h1,h2,p {margin:.4rem 0}
h1 {font-size:1.65rem}
h2 {font-size:1.2rem}
p {white-space:pre-wrap; color:#ccd7df}
small,a {color:#72e2c3}
section {border-top:1px solid #364754; padding-top:1rem}
input {position:absolute; opacity:0; width:1px; height:1px}
label {display:inline-block; margin:.5rem .4rem .5rem 0; padding:.4rem .8rem;
       border:1px solid #506474; border-radius:.45rem; cursor:pointer}
input:focus-visible + label {outline:2px solid white; outline-offset:2px}
label:hover {border-color:#72e2c3}
input:checked + label {background:#72e2c3; color:#082b2c; border-color:transparent}
.images {overflow:auto; max-height:74vh; background:black}
img {margin:auto; max-width:100%; max-height:74vh}
.voxels img {width:100%; object-fit:contain; image-rendering:pixelated}
input[type=checkbox]:checked ~ .images img {width:auto; max-width:none; max-height:none}
section div > * {display:none}
"""


def write_report(path, *, title, summary, panels):
    """Write a new private page. Each panel compares a source and one or more fits."""
    if not panels:
        raise ValueError("A report needs at least one view")
    rules = []
    for i, panel in enumerate(panels):
        if len(panel["images"]) < 2:
            raise ValueError(
                "Each view needs a source and a recommended reconstruction"
            )
        for j, image in enumerate(panel["images"]):
            swc = image.get("swc")
            if swc is not None and not re.fullmatch(
                r"[A-Za-z0-9_-][A-Za-z0-9._-]*\.swc", swc
            ):
                raise ValueError("Expected a sibling SWC filename")
            # One selector switches both the image and its explanation. The
            # scroll container stays in place when comparing at native size.
            rules.append(f"#v{i}-{j}:checked ~ div .v{j} {{display:block}}")

    def private(name, flags):
        return os.open(name, flags, 0o600)

    with open(path, "x", encoding="utf-8", opener=private) as out:
        out.write(f"""<!doctype html>
<html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; img-src data:; style-src 'unsafe-inline'">
<title>{escape(title)}</title>
<style>{_STYLE}{" ".join(rules)}</style>
<header><small>ATLAS · TRACING REVIEW</small>
<h1>{escape(title)}</h1><p>{escape(summary)}</p></header>
""")
        for i, panel in enumerate(panels):
            out.write(
                f"<section><h2>{escape(panel['title'])}</h2><p>{escape(panel['note'])}</p>"
            )
            for j, image in enumerate(panel["images"]):
                checked = " checked" if j == 1 else ""
                out.write(
                    f'<input type="radio" name="view{i}" id="v{i}-{j}"{checked}>'
                    f'<label for="v{i}-{j}">{escape(image["label"])}</label>'
                )
            frame = "images voxels" if panel.get("voxel_grid") else "images"
            out.write(
                f'<input type="checkbox" id="zoom{i}"><label for="zoom{i}">Native size</label>'
                f'<div class="{frame}">'
            )
            for j, image in enumerate(panel["images"]):
                encoded = b64encode(image["png"]).decode("ascii")
                out.write(
                    f'<img class="v{j}" alt="{escape(image["label"])}" src="data:image/png;base64,{encoded}">'
                )
            out.write('</div><div aria-live="polite">')
            for j, image in enumerate(panel["images"]):
                out.write(f'<p class="v{j}">{escape(image["reason"])}')
                if swc := image.get("swc"):
                    out.write(f' <a href="{swc}" download>Download SWC</a>')
                out.write("</p>")
            out.write("</div></section>\n")
        out.write("</html>\n")
