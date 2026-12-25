"""List the draws of a RenderDoc capture that touched a pixel, with the outputs of each shader.

    RDC=capture.rdc OUT=folder EVENT=5000 PIXEL=960,1000 qrenderdoc --python pixel.py

EVENT is a draw that has the render targets of interest bound. Writes OUT/pixel.txt.
Shaders that touched the pixel are saved as OUT/NAME.spvasm.
"""
import os
import traceback

import renderdoc as rd

OUT = os.environ["OUT"]
os.makedirs(OUT, exist_ok=True)
log = open(os.path.join(OUT, "pixel.txt"), "w")


def say(*words):
    print(*words, file=log, flush=True)


def main():
    capture = rd.OpenCaptureFile()
    capture.OpenFile(os.environ["RDC"], "", None)
    _, controller = capture.OpenCapture(rd.ReplayOptions(), None)
    names = {r.resourceId: r.name for r in controller.GetResources()}
    event = int(os.environ["EVENT"])
    x, y = map(int, os.environ["PIXEL"].split(","))
    controller.SetFrameEvent(event, True)
    null = rd.ResourceId.Null()
    targets = [t.resource for t in controller.GetPipelineState().GetOutputTargets()]
    say("targets", [names.get(t, "-")[-60:] for t in targets])
    touched = {}
    for slot, target in enumerate(targets):
        if target == null:
            continue
        for change in controller.PixelHistory(target, x, y, rd.Subresource(0, 0, 0), rd.CompType.Typeless):
            if change.eventId <= event:
                touched.setdefault(change.eventId, []).append((slot, change))
    seen = set()
    for number in sorted(touched):
        controller.SetFrameEvent(number, True)
        pipeline = controller.GetPipelineState()
        shader = pipeline.GetShader(rd.ShaderStage.Pixel)
        say("event", number, names.get(shader))
        bound = pipeline.GetOutputTargets()
        say("   bound", [names.get(t.resource, "-").split(" ")[-7:-6] if t.resource != null else "-" for t in bound])
        say("   masks", [hex(b.writeMask) for b in pipeline.GetColorBlends()],
            "blend", [bool(b.enabled) for b in pipeline.GetColorBlends()])
        for slot, change in touched[number]:
            say("   target", slot, "passed" if change.Passed() else "rejected",
                "shader", [round(v, 4) for v in change.shaderOut.col.floatValue],
                "after", [round(v, 4) for v in change.postMod.col.floatValue])
        if shader != null and shader not in seen:
            seen.add(shader)
            reflection = pipeline.GetShaderReflection(rd.ShaderStage.Pixel)
            say("   outputs", [(o.varName or o.semanticName, o.regIndex, o.compCount) for o in reflection.outputSignature])
            text = controller.DisassembleShader(pipeline.GetGraphicsPipelineObject(), reflection, "")
            with open(os.path.join(OUT, names.get(shader).replace(" ", "_") + ".spvasm"), "w") as file:
                file.write(text)
    controller.Shutdown()
    capture.Shutdown()


try:
    main()
except Exception:
    say(traceback.format_exc())
log.close()
os._exit(0)
