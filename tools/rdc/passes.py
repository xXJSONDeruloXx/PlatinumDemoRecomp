"""List the passes of a RenderDoc capture and save what each one drew.

    RDC=capture.rdc OUT=folder qrenderdoc --python passes.py

Writes OUT/passes.txt, and one PNG per render target at the end of every pass.
"""
import os
import traceback

import renderdoc as rd

OUT = os.environ["OUT"]
MIN_WIDTH = int(os.environ.get("MIN_WIDTH", "480"))
os.makedirs(OUT, exist_ok=True)
log = open(os.path.join(OUT, "passes.txt"), "w")


def say(*words):
    log.write(" ".join(str(w) for w in words) + "\n")
    log.flush()


def flatten(actions):
    for action in actions:
        yield action
        yield from flatten(action.children)


def save(controller, resource, name, textures):
    info = textures.get(resource)
    if info is None:
        return
    texture = rd.TextureSave()
    texture.resourceId = resource
    texture.destType = rd.FileType.PNG
    texture.mip = 0
    texture.slice.sliceIndex = 0
    texture.alpha = rd.AlphaMapping.Discard
    low, high = controller.GetMinMax(resource, rd.Subresource(0, 0, 0), rd.CompType.Typeless)
    if info.format.compType in (rd.CompType.UInt, rd.CompType.SInt):
        say("      range", list(low.uintValue), list(high.uintValue))
    else:
        say("      range", [round(v, 4) for v in low.floatValue], [round(v, 4) for v in high.floatValue])
    if info.format.compType in (rd.CompType.Float, rd.CompType.Depth):
        texture.comp.blackPoint = 0.0
        texture.comp.whitePoint = max(1e-6, min(1.0, max(high.floatValue[:3])))
    controller.SaveTexture(texture, os.path.join(OUT, name + ".png"))


def main():
    capture = rd.OpenCaptureFile()
    capture.OpenFile(os.environ["RDC"], "", None)
    status, controller = capture.OpenCapture(rd.ReplayOptions(), None)
    if status != rd.ResultCode.Succeeded:
        say("cannot replay", status)
        return
    textures = {t.resourceId: t for t in controller.GetTextures()}
    names = {r.resourceId: r.name for r in controller.GetResources()}
    wanted = rd.ActionFlags.Drawcall | rd.ActionFlags.Dispatch | rd.ActionFlags.Clear | rd.ActionFlags.Copy
    actions = [a for a in flatten(controller.GetRootActions()) if a.flags & wanted]
    say(len(actions), "actions")
    null = rd.ResourceId.Null()
    groups = []
    for action in actions:
        targets = tuple(o for o in list(action.outputs) + [action.depthOut] if o != null)
        kind = ("dispatch" if action.flags & rd.ActionFlags.Dispatch
                else "copy" if action.flags & rd.ActionFlags.Copy
                else "clear" if action.flags & rd.ActionFlags.Clear else "draw")
        if groups and groups[-1][0] == (kind, targets) and kind == "draw":
            groups[-1][1].append(action)
        else:
            groups.append(((kind, targets), [action]))
    label = None
    for number, ((kind, targets), members) in enumerate(groups):
        last = members[-1]
        path, parent = [], last.parent
        while parent is not None:
            path.insert(0, parent.customName)
            parent = parent.parent
        if path != label:
            say("==", " / ".join(path))
            label = path
        say("%03d %s events %d-%d (%d)" % (number, kind, members[0].eventId, last.eventId, len(members)))
        if kind == "copy":
            say("     ", names.get(last.copySource), "->", names.get(last.copyDestination))
        pipeline = None
        if kind in ("draw", "dispatch"):
            controller.SetFrameEvent(last.eventId, False)
            pipeline = controller.GetPipelineState()
            stage = rd.ShaderStage.Pixel if kind == "draw" else rd.ShaderStage.Compute
            say("      shader", names.get(pipeline.GetShader(stage)))
            if kind == "dispatch":
                targets = tuple(b.descriptor.resource for b in pipeline.GetReadWriteResources(stage)
                                if b.descriptor.resource in textures)
        for target in targets:
            info = textures.get(target)
            if info:
                say("     ", names.get(target), info.width, "x", info.height, info.format.Name())
        if pipeline:
            for index, target in enumerate(targets):
                if target in textures and textures[target].width >= MIN_WIDTH:
                    save(controller, target, "%03d_%d" % (number, index), textures)
    controller.Shutdown()
    capture.Shutdown()


try:
    main()
except Exception:
    say(traceback.format_exc())
log.close()
os._exit(0)
