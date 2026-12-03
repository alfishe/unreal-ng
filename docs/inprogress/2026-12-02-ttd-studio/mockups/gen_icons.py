"""TTD Studio icon set: 24 x 24 grid, 1.75 px round strokes, currentColor.

Writes icons/<name>.svg (for Qt resources: QIcon / QSvgRenderer, recolored per theme) and icons.js (the same
paths for the HTML mockup, which also draws them on canvas through Path2D).
"""
import json
from pathlib import Path

OUT = Path(__file__).resolve().parent


def c(x, y, r):
    """A circle as path data."""
    return f"M{x - r} {y}a{r} {r} 0 1 0 {2 * r} 0a{r} {r} 0 1 0 {-2 * r} 0z"


S, F = "s", "f"  # stroke, fill
ICONS = {
    # transport
    "play": [("M8.5 5.8v12.4a.8.8 0 0 0 1.2.7l10-6.2a.8.8 0 0 0 0-1.4l-10-6.2a.8.8 0 0 0-1.2.7z", F)],
    "pause": [("M7.5 5.5h3v13h-3zM13.5 5.5h3v13h-3z", F)],
    "reverse": [("M15.5 5.8v12.4a.8.8 0 0 1-1.2.7l-10-6.2a.8.8 0 0 1 0-1.4l10-6.2a.8.8 0 0 1 1.2.7z", F)],
    "step-back": [("M18 7v10l-7.5-5z", F), ("M7 6.5v11", S)],
    "step-fwd": [("M6 7v10l7.5-5z", F), ("M17 6.5v11", S)],
    "to-start": [("M5 6v12", S), ("M13 7v10l-6.5-5zM20 7v10l-6.5-5z", F)],
    "to-end": [("M19 6v12", S), ("M11 7v10l6.5-5zM4 7v10l6.5-5z", F)],
    "prev-marker": [("M15.5 8l4 4-4 4-4-4z", S), ("M9 12H3.5M6 9.5 3.5 12 6 14.5", S)],
    "next-marker": [("M8.5 8l4 4-4 4-4-4z", S), ("M15 12h5.5M18 9.5l2.5 2.5-2.5 2.5", S)],
    "record": [(c(12, 12, 5.5), F)],
    "loop": [("M4.5 12a4.5 4.5 0 0 1 4.5-4.5h8M14.5 5l2.5 2.5-2.5 2.5", S),
             ("M19.5 12a4.5 4.5 0 0 1-4.5 4.5H7M9.5 19 7 16.5 9.5 14", S)],
    "follow": [(c(12, 12, 4.5), S), ("M12 3v4M12 17v4M3 12h4M17 12h4", S)],
    "snap": [("M6 4.5h4V12a2 2 0 0 0 4 0V4.5h4V12a6 6 0 0 1-12 0z", S), ("M6 8.5h4M14 8.5h4", S)],
    "zoom-fit": [("M4 9V4h5M20 9V4h-5M4 15v5h5M20 15v5h-5", S)],
    # branches and edits
    "branch": [(c(7, 5.5, 1.9), S), (c(7, 18.5, 1.9), S), (c(17, 7, 1.9), S),
               ("M7 7.4v9.2M17 8.9c0 4.6-10 2.6-10 7", S)],
    "switch": [("M3.5 12h11M10.5 8l4 4-4 4", S), ("M19.5 5v14", S)],
    "pencil": [("M5 19l1-4.2 9.6-9.6a2 2 0 0 1 2.8 2.8L8.8 17.6z", S), ("M13.8 7l3.2 3.2", S)],
    "tag": [("M4 12.6V4.5h8.1l7.6 7.6a1.5 1.5 0 0 1 0 2.1l-5.4 5.4a1.5 1.5 0 0 1-2.1 0z", S), (c(8.3, 8.8, 1.3), F)],
    "note": [("M6 3.8h8.5l4 4V20H6z", S), ("M14 3.8v4.5h4.5M9 12.5h6M9 16h4", S)],
    "pin": [("M14.6 4.2l5.2 5.2-2.6 1.3-3.6 3.6.4 3.9-1.6 1.6-6.4-6.4 1.6-1.6 3.9.4 3.6-3.6z", S),
            ("M8.2 15.8 4 20", S)],
    "star": [("M12 3.8l2.5 5.1 5.6.8-4 3.9 1 5.6-5.1-2.7-5.1 2.7 1-5.6-4-3.9 5.6-.8z", F)],
    "compare": [("M4 5h6.5v14H4zM13.5 5H20v14h-6.5z", S), ("M7.25 9v6M16.75 9v6", S)],
    "save": [("M12 4v10.5M7.5 10 12 14.5l4.5-4.5", S), ("M5 19.5h14", S)],
    "trash": [("M4.5 7h15M9.5 4h5M6.8 7l.9 12.5h8.6l.9-12.5", S), ("M10.2 10.5v6M13.8 10.5v6", S)],
    "undo": [("M9 6.5 4.5 11 9 15.5", S), ("M4.5 11H14a5 5 0 0 1 0 10h-2.5", S)],
    "revert": [("M7 7l10 10M17 7 7 17", S)],
    "insert": [("M12 5v14M5 12h14", S)],
    "move": [("M3.5 12h17M7 8.5 3.5 12 7 15.5M17 8.5l3.5 3.5-3.5 3.5", S)],
    # window
    "plug": [("M9 3.5v4M15 3.5v4M6.5 7.5h11v3.5a5.5 5.5 0 0 1-11 0z", S), ("M12 16.5v4", S)],
    "moon": [("M19.2 14.6A7.6 7.6 0 1 1 9.4 4.8a6 6 0 0 0 9.8 9.8z", S)],
    "help": [(c(12, 12, 8.5), S), ("M9.6 9.6a2.5 2.5 0 1 1 3.5 2.3c-.7.3-1.1.8-1.1 1.5v.4", S), (c(12, 16.8, .9), F)],
    "chevron-down": [("M7 10l5 5 5-5", S)],
    "chevron-right": [("M10 7l5 5-5 5", S)],
    "more": [(c(6, 12, 1.4), F), (c(12, 12, 1.4), F), (c(18, 12, 1.4), F)],
    # tracks
    "eye": [("M2.5 12s3.5-6.5 9.5-6.5 9.5 6.5 9.5 6.5-3.5 6.5-9.5 6.5S2.5 12 2.5 12z", S), (c(12, 12, 2.8), S)],
    "lock": [("M6.5 11h11v8.5h-11z", S), ("M9 11V8a3 3 0 0 1 6 0v3", S)],
    "film": [("M4 5h16v14H4z", S), ("M8 5v14M16 5v14M4 9.5h4M4 14.5h4M16 9.5h4M16 14.5h4", S)],
    "phases": [("M12 4 3.5 8.5 12 13l8.5-4.5z", S), ("M3.5 12.5 12 17l8.5-4.5", S)],
    "keyboard": [("M3.5 6.5h17v11h-17z", S), ("M7 10h.01M10 10h.01M13 10h.01M16 10h.01M7.5 14h9", S)],
    "ports": [("M4 9h12M12.5 5.5 16 9l-3.5 3.5", S), ("M20 15H8M11.5 11.5 8 15l3.5 3.5", S)],
    "chip": [("M7 7h10v10H7z", S), ("M10 4v3M14 4v3M10 17v3M14 17v3M4 10h3M4 14h3M17 10h3M17 14h3", S)],
    "marker": [("M12 4.5 19.5 12 12 19.5 4.5 12z", S)],
}


def svg(parts):
    body = []
    for d, mode in parts:
        if mode == F:
            body.append(f'<path d="{d}" fill="currentColor"/>')
        else:
            body.append(f'<path d="{d}" fill="none" stroke="currentColor" stroke-width="1.75" '
                        f'stroke-linecap="round" stroke-linejoin="round"/>')
    return ('<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24">'
            + "".join(body) + "</svg>\n")


(OUT / "icons").mkdir(exist_ok=True)
for name, parts in ICONS.items():
    (OUT / "icons" / f"{name}.svg").write_text(svg(parts))
(OUT / "icons.js").write_text("const ICONS=" + json.dumps(ICONS) + ";\n")
print(len(ICONS), "icons")
