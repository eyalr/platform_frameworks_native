"""Input fixtures shared by the untimed comparisons and balanced timings."""

from dataclasses import replace

from replay import Frame, geometries

SOLID_HITS = {"solid-held", "solid-held-after-edit"}

# Explicit expected proof decisions. Missing names must bypass comparison.
GOLDEN_PROOF = {
    "held-app": True,
    "held-app-moving-foreground": True,
    "hidden-app-write-same-texture": False,
    "after-hidden-app-write": True,
    "relatch-same-texture-and-pixels": True,
    "held-after-relatch": True,
    "held-after-fence-change": True,
    "main-submit-failure": True,
    "held-after-main-recovery": True,
    "held-after-async-recovery": True,
    "held-fractional-crop": True,
    "sampling-alpha-transform": False,
    "shared-hidden-write": False,
    "shared-held": True,
    "mixed-solid-edit": False,
    "wallpaper-held": True,
    "hidden-wallpaper-write-same-texture": False,
    "after-hidden-wallpaper-write": True,
    "after-gap": True,
    "mixed-held": True,
    "mixed-held-after-edit": True,
}


def frames(Source, width, height):
    full, crop, crossfade = geometries(width, height)
    crop = (*crop[:4], 28)
    app = Source(101)
    wallpaper = replace(app, wallpaper_only=True)
    protected = replace(app, protected=True)
    front = replace(app, front=True)
    shared = replace(app, shared=True)
    relatch = replace(app, latch=102, damage="empty")
    updated = replace(relatch, latch=103, buffer_id=5, payload=1)
    fenced = replace(updated, app_fence=2, payload=2)
    mixed = replace(updated, overlay=.22, alpha=.74)
    changed_overlay = replace(mixed, overlay=.78)
    solid = replace(app, solid=.23)
    changed_solid = replace(solid, solid=.81)
    return {
        "prime": Frame(full, app, reset=True),
        "warm-after-prime": Frame(full, app),
        "held-app": Frame(full, app),
        "held-app-moving-foreground": Frame(full, app),
        "hidden-app-write-same-texture": Frame(full, app, rewrite=("app", (.99, .11, .74, 1.))),
        "after-hidden-app-write": Frame(full, app),
        "relatch-same-texture-and-pixels": Frame(full, relatch),
        "different-hardware-id-new-buffer": Frame(full, updated),
        "held-after-relatch": Frame(full, updated),
        "main-submit-failure": Frame(full, updated, main_ok=False),
        "after-main-failure": Frame(full, updated),
        "held-after-main-recovery": Frame(full, updated),
        "async-submit-failure": Frame(full, replace(updated, latch=104, buffer_id=6, payload=2), async_ok=False),
        "after-async-failure": Frame(full, updated),
        "held-after-async-recovery": Frame(full, updated),
        "same-hardware-id-changed-fence": Frame(full, fenced),
        "held-after-fence-change": Frame(full, fenced),
        "fractional-crop": Frame(crop, updated),
        "held-fractional-crop": Frame(crop, updated),
        "sampling-alpha-transform": Frame(crop, replace(
            updated, nearest=True, alpha=.72, transform=(1.03, .98, .0625, -.125))),
        "small-radius-crossfade": Frame(crossfade, updated),
        "held-crossfade": Frame(crossfade, updated),
        "fractional-final-alpha": Frame((*crop[:4], 12), updated),
        "held-fractional-final-alpha": Frame((*crop[:4], 12), updated),
        "protected": Frame(crop, protected, reset=True),
        "protected-held": Frame(crop, protected),
        "front": Frame(crop, front, reset=True),
        "front-warm": Frame(crop, front),
        "front-hidden-write": Frame(crop, front, rewrite=("app", (.05, .91, .16, 1.))),
        "front-held": Frame(crop, front),
        "shared": Frame(crop, shared, reset=True),
        "shared-warm": Frame(crop, shared),
        "shared-hidden-write": Frame(crop, shared, rewrite=("app", (.89, .17, .02, 1.))),
        "shared-held": Frame(crop, shared),
        "wallpaper": Frame(crop, wallpaper, reset=True),
        "wallpaper-warm": Frame(crop, wallpaper),
        "wallpaper-held": Frame(crop, wallpaper),
        "hidden-wallpaper-write-same-texture": Frame(
            crop, wallpaper, rewrite=("wallpaper", (.95, .18, .66, 1.))),
        "after-hidden-wallpaper-write": Frame(crop, wallpaper),
        "gap": Frame(crop, wallpaper, gap=1),
        "after-gap": Frame(crop, wallpaper),
        "unsupported": Frame(crop, wallpaper, eligible=False),
        "after-unsupported": Frame(crop, wallpaper),
        "mixed": Frame(crop, mixed),
        "mixed-held": Frame(crop, mixed),
        "mixed-solid-edit": Frame(crop, changed_overlay),
        "mixed-held-after-edit": Frame(crop, changed_overlay),
        "solid": Frame(full, solid, reset=True),
        "solid-warm": Frame(full, solid),
        "solid-held": Frame(full, solid),
        "solid-edit": Frame(full, changed_solid),
        "solid-held-after-edit": Frame(full, changed_solid),
    }


WORKLOADS = ("held-app-full", "held-wallpaper-crop", "mixed-app-navigation",
             "changing-app-full", "hidden-writes", "held-solid-crop")


def trial_input(Source, workload, number, width, height):
    full, crop, _ = geometries(width, height)
    crop = (*crop[:4], 28)
    if workload == "held-app-full":
        return full, Source(1), True, None
    if workload == "held-wallpaper-crop":
        return crop, Source(1, wallpaper_only=True), True, None
    if workload == "held-solid-crop":
        return crop, Source(1, solid=.23), True, None
    if workload == "changing-app-full":
        return full, Source(1, buffer_id=4 + number % 3, payload=number % 3, damage="empty"), False, None
    if workload == "hidden-writes":
        return full, Source(1), False, ("app", (.05, .91, .16, 1.) if number % 2
                                         else (.89, .17, .02, 1.))
    cycle, phase = divmod(number, 8)
    if phase in (0, 1):
        return full, Source(1, wallpaper_only=True), phase == 1, None
    if phase < 5:
        return crop, Source(1000 + cycle * 2, payload=cycle % 4, alpha=.74), phase != 2, None
    return full, Source(1001 + cycle * 2, payload=(cycle + 1) % 4), phase != 5, None
