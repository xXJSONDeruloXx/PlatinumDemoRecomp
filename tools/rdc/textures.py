"""List the textures of a RenderDoc capture whose names match, with their value range at an event.

    RDC=capture.rdc OUT=folder EVENT=5218 MATCH=0x26d qrenderdoc --python textures.py

Writes OUT/textures.txt.
"""
import os
import re
import traceback

import renderdoc as rd

OUT = os.environ["OUT"]
os.makedirs(OUT, exist_ok=True)


def main(say):
    capture = rd.OpenCaptureFile()
    capture.OpenFile(os.environ["RDC"], "", None)
    _, controller = capture.OpenCapture(rd.ReplayOptions(), None)
    controller.SetFrameEvent(int(os.environ["EVENT"]), True)
    names = {r.resourceId: r.name for r in controller.GetResources()}
    match = re.compile(os.environ.get("MATCH", ""))
    for texture in controller.GetTextures():
        name = names.get(texture.resourceId, "")
        if not match.search(name):
            continue
        low, high = controller.GetMinMax(texture.resourceId, rd.Subresource(0, 0, 0), rd.CompType.Typeless)
        uses = [(u.eventId, str(u.usage)) for u in controller.GetUsage(texture.resourceId)]
        say(name, texture.format.Name(), "x".join(map(str, (texture.width, texture.height, texture.depth, texture.arraysize))))
        say("   ", [round(v, 5) for v in low.floatValue], [round(v, 5) for v in high.floatValue], uses[:6], len(uses))
    controller.Shutdown()
    capture.Shutdown()


with open(os.path.join(OUT, "textures.txt"), "w") as out:
    try:
        main(lambda *words: print(*words, file=out, flush=True))
    except Exception:
        out.write(traceback.format_exc())
os._exit(0)
