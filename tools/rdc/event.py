"""Show what single events of a RenderDoc capture read and write, and save those textures.

    RDC=capture.rdc OUT=folder EVENTS=5640,5648 qrenderdoc --python event.py

Writes OUT/EVENT.txt with bindings and buffer contents, and a PNG per texture.
"""
import os
import struct
import traceback

import renderdoc as rd

OUT = os.environ["OUT"]
os.makedirs(OUT, exist_ok=True)
INTEGER = (rd.CompType.UInt, rd.CompType.SInt)


def save(controller, resource, view, name, info):
    texture = rd.TextureSave()
    texture.resourceId = resource
    texture.destType = rd.FileType.PNG
    texture.mip = view.firstMip
    texture.slice.sliceIndex = view.firstSlice
    texture.alpha = rd.AlphaMapping.Discard
    low, high = controller.GetMinMax(resource, rd.Subresource(view.firstMip, view.firstSlice, 0), rd.CompType.Typeless)
    if info.format.compType in (rd.CompType.Float, rd.CompType.Depth):
        texture.comp.blackPoint = 0.0
        texture.comp.whitePoint = max(1e-6, min(1.0, max(high.floatValue[:3])))
    controller.SaveTexture(texture, os.path.join(OUT, name + ".png"))
    if info.format.compType in INTEGER:
        return list(low.uintValue), list(high.uintValue)
    return [round(v, 4) for v in low.floatValue], [round(v, 4) for v in high.floatValue]


def show(controller, event, textures, names, say):
    controller.SetFrameEvent(event, True)
    pipeline = controller.GetPipelineState()
    null = rd.ResourceId.Null()
    stages = [rd.ShaderStage.Vertex, rd.ShaderStage.Pixel]
    if pipeline.GetShader(rd.ShaderStage.Compute) != null and pipeline.GetShader(rd.ShaderStage.Vertex) == null:
        stages = [rd.ShaderStage.Compute]
    for stage in stages:
        say(stage, names.get(pipeline.GetShader(stage)))
        for kind, used in (("in", pipeline.GetReadOnlyResources(stage, True)),
                           ("rw", pipeline.GetReadWriteResources(stage, True))):
            for item in used:
                view = item.descriptor
                info = textures.get(view.resource)
                where = "  %s #%d[%d]" % (kind, item.access.index, item.access.arrayElement)
                if info:
                    name = "%d_%s%d_%d" % (event, kind, item.access.index, item.access.arrayElement)
                    say(where, names.get(view.resource), "mip %d+%d slice %d+%d" % (
                        view.firstMip, view.numMips, view.firstSlice, view.numSlices), view.format.Name())
                    say("      ", *save(controller, view.resource, view, name, info))
                elif view.resource != null:
                    say(where, names.get(view.resource), "offset", hex(view.byteOffset), "size", hex(view.byteSize))
                    data = controller.GetBufferData(view.resource, view.byteOffset, min(view.byteSize, 1024))
                    count = len(data) // 4
                    floats = struct.unpack("<%df" % count, data[:count * 4])
                    words = struct.unpack("<%dI" % count, data[:count * 4])
                    for i in range(0, count, 4):
                        say("      %3d:" % (i // 4), " ".join("%12.5g" % v for v in floats[i:i + 4]),
                            "  ", " ".join("%08x" % v for v in words[i:i + 4]))
                else:
                    say(where, "nothing bound")
    for number, target in enumerate(list(pipeline.GetOutputTargets()) + [pipeline.GetDepthTarget()]):
        info = textures.get(target.resource)
        if info:
            say("  out", number, names.get(target.resource))
            say("      ", *save(controller, target.resource, target, "%d_out%d" % (event, number), info))
    for number, blend in enumerate(pipeline.GetColorBlends()):
        if blend.enabled:
            say("  blend", number, blend.colorBlend.source, blend.colorBlend.operation, blend.colorBlend.destination)


def main():
    capture = rd.OpenCaptureFile()
    capture.OpenFile(os.environ["RDC"], "", None)
    _, controller = capture.OpenCapture(rd.ReplayOptions(), None)
    textures = {t.resourceId: t for t in controller.GetTextures()}
    names = {r.resourceId: r.name for r in controller.GetResources()}
    for event in map(int, os.environ["EVENTS"].split(",")):
        with open(os.path.join(OUT, "%d.txt" % event), "w") as out:
            try:
                show(controller, event, textures, names, lambda *words: print(*words, file=out, flush=True))
            except Exception:
                print(traceback.format_exc(), file=out)
    controller.Shutdown()
    capture.Shutdown()


try:
    main()
except Exception:
    with open(os.path.join(OUT, "error.txt"), "w") as error:
        error.write(traceback.format_exc())
os._exit(0)
