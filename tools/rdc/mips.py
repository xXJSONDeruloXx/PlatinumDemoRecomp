"""Save every mip level of the mipmapped float textures that a pixel shader reads.

    RDC=capture.rdc OUT=folder EVENT=5640 qrenderdoc --python mips.py

Writes the levels as raw 32 bit floats, OUT/in0_mip1_960x540.raw, for tools/rdc/show_mips.py.
"""
import os
import traceback

import renderdoc as rd

OUT = os.environ["OUT"]
os.makedirs(OUT, exist_ok=True)


def main(say):
    capture = rd.OpenCaptureFile()
    capture.OpenFile(os.environ["RDC"], "", None)
    _, controller = capture.OpenCapture(rd.ReplayOptions(), None)
    controller.SetFrameEvent(int(os.environ["EVENT"]), True)
    textures = {t.resourceId: t for t in controller.GetTextures()}
    names = {r.resourceId: r.name for r in controller.GetResources()}
    for slot, used in enumerate(controller.GetPipelineState().GetReadOnlyResources(rd.ShaderStage.Pixel)):
        resource = used.descriptor.resource
        texture = textures.get(resource)
        if not texture or texture.mips < 2:
            continue
        say(slot, names[resource])
        for mip in range(texture.mips):
            size = f"{max(1, texture.width >> mip)}x{max(1, texture.height >> mip)}"
            with open(os.path.join(OUT, f"in{slot}_mip{mip}_{size}.raw"), "wb") as file:
                file.write(controller.GetTextureData(resource, rd.Subresource(mip, 0, 0)))
    controller.Shutdown()
    capture.Shutdown()


with open(os.path.join(OUT, "mips.txt"), "w") as log:
    try:
        main(lambda *words: log.write(" ".join(str(w) for w in words) + "\n"))
    except Exception:
        log.write(traceback.format_exc())
os._exit(0)
