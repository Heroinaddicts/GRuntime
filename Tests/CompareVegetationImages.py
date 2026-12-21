"""Convert benchmark RGBA8 readbacks to PNG and compare vegetation at native resolution."""
import argparse
import hashlib
import json
from pathlib import Path

import numpy as np
from PIL import Image


VIEWS = ("full", "background", "near", "middle", "far", "specimen-background")


def load_frames(directory, width, height):
    frames = {}
    for name in VIEWS:
        path = directory / (name + ".rgba")
        pixels = path.read_bytes()
        if len(pixels) != width * height * 4:
            raise ValueError(f"{path} has {len(pixels)} bytes, expected {width * height * 4}")
        frame = np.frombuffer(pixels, np.uint8).reshape(height, width, 4)
        Image.fromarray(frame).save(directory / (name + ".png"))
        frames[name] = frame
    return frames


def smooth(image, radius=5, sigma=1.5):
    # Separable Gaussian for luminance SSIM. Only valid centers enter the reported means.
    weights = np.exp(-np.arange(-radius, radius + 1, dtype=float) ** 2 / (2 * sigma ** 2))
    weights /= weights.sum()
    h, w = image.shape
    horizontal = np.pad(image, ((0, 0), (radius, radius)), mode="reflect")
    image = sum(weight * horizontal[:, i:i + w] for i, weight in enumerate(weights))
    vertical = np.pad(image, ((radius, radius), (0, 0)), mode="reflect")
    return sum(weight * vertical[i:i + h] for i, weight in enumerate(weights))


def luminance_ssim(before, after):
    luma = np.array([0.2126, 0.7152, 0.0722])
    x, y = before @ luma, after @ luma
    mx, my = smooth(x), smooth(y)
    vx = np.maximum(0, smooth(x * x) - mx * mx)
    vy = np.maximum(0, smooth(y * y) - my * my)
    covariance = smooth(x * y) - mx * my
    c1, c2 = (255 * .01) ** 2, (255 * .03) ** 2
    return ((2 * mx * my + c1) * (2 * covariance + c2)) / (
        (mx * mx + my * my + c1) * (vx + vy + c2))


def compare_frame(before, after, background_before, background_after):
    # A pixel belongs to the visible plant mask if the plant changes any RGB byte.
    source_mask = np.any(before[:, :, :3] != background_before[:, :, :3], axis=2)
    lod_mask = np.any(after[:, :, :3] != background_after[:, :, :3], axis=2)
    mask = source_mask | lod_mask
    if not mask.any():
        raise ValueError("Both frames have an empty vegetation mask")
    x, y = before[:, :, :3].astype(float), after[:, :, :3].astype(float)
    error = np.abs(x - y)
    luma = np.array([0.2126, 0.7152, 0.0722])
    source_y, lod_y = x @ luma, y @ luma
    delta_y = lod_y - source_y
    similarity = luminance_ssim(x, y)[5:-5, 5:-5]
    valid_mask = mask[5:-5, 5:-5]
    if not valid_mask.any():
        raise ValueError("Vegetation has no valid SSIM window centers")
    intersection = (source_mask & lod_mask).sum()
    result = {
        "before_sha256": hashlib.sha256(before.tobytes()).hexdigest(),
        "after_sha256": hashlib.sha256(after.tobytes()).hexdigest(),
        "total_pixels": int(mask.size), "union_foreground_pixels": int(mask.sum()),
        "before_foreground_pixels": int(source_mask.sum()), "after_foreground_pixels": int(lod_mask.sum()),
        "silhouette_iou": float(intersection / mask.sum()),
        "lost_foreground_pixels": int((source_mask & ~lod_mask).sum()),
        "gained_foreground_pixels": int((lod_mask & ~source_mask).sum()),
        "changed_alpha_pixels": int((before[:, :, 3] != after[:, :, 3]).sum()),
        "all_changed_rgb_pixels": int(np.any(error > 0, axis=2).sum()),
        "all_rgb_mae": float(error.mean()), "all_y_ssim": float(similarity.mean()),
        "foreground_rgb_mae": float(error[mask].mean()),
        "foreground_mean_luma_before": float(source_y[mask].mean()),
        "foreground_mean_luma_after": float(lod_y[mask].mean()),
        "foreground_luma_bias": float(delta_y[mask].mean()),
        "foreground_luma_mae": float(np.abs(delta_y[mask]).mean()),
        "foreground_y_ssim": float(similarity[valid_mask].mean()),
        "foreground_p95_max_channel_error": float(np.percentile(error.max(axis=2)[mask], 95)),
        "foreground_pixels_above_8": int((mask & (error.max(axis=2) > 8)).sum()),
    }
    # Filter the full image before sampling the visible vegetation mask. This keeps
    # the captured background colors along the edges and avoids introducing black halos.
    result["lowpass_foreground_luma"] = {}
    for radius, sigma in ((2, 1.0), (5, 1.5)):
        delta = smooth(delta_y, radius=radius, sigma=sigma)[mask]
        result["lowpass_foreground_luma"][str(radius * 2 + 1)] = {
            "sigma": sigma, "mae": float(np.abs(delta).mean()),
            "mean_bias": float(delta.mean()), "p95_abs": float(np.percentile(np.abs(delta), 95)),
            "fraction_darker_by_more_than_8": float(np.mean(delta < -8.0)),
        }
    return result, mask, error


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path, help="Directory containing Runtime capture .rgba files")
    parser.add_argument("after", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--width", type=int, default=960)
    parser.add_argument("--height", type=int, default=540)
    args = parser.parse_args()
    if min(args.width, args.height) < 11:
        parser.error("Images must be at least 11 pixels on each side")
    frames = [load_frames(path, args.width, args.height) for path in (args.before, args.after)]
    args.output.mkdir(parents=True, exist_ok=True)
    report = {"width": args.width, "height": args.height, "background_rgb_changes": {}, "views": {}}
    for name in ("background", "specimen-background"):
        changed = np.any(frames[0][name][:, :, :3] != frames[1][name][:, :, :3], axis=2)
        report["background_rgb_changes"][name] = int(changed.sum())
    for name in ("full", "near", "middle", "far"):
        background = "background" if name == "full" else "specimen-background"
        result, mask, error = compare_frame(frames[0][name], frames[1][name],
                                             frames[0][background], frames[1][background])
        report["views"][name] = result
        Image.fromarray((mask * 255).astype(np.uint8)).save(args.output / f"{name}-foreground.png")
        heat = np.zeros_like(frames[0][name][:, :, :3])
        heat[:, :, 0] = np.minimum(255, error.max(axis=2) * 4).astype(np.uint8)
        Image.fromarray(heat).save(args.output / f"{name}-error-x4.png")
        if name == "full":
            # Use a fixed crop at the center of the orthographic grass field.
            box = (args.width * 13 // 40, args.height * 5 // 18,
                   args.width * 27 // 40, args.height * 13 // 18)
        else:
            yy, xx = np.where(mask)
            box = (max(0, int(xx.min()) - 4), max(0, int(yy.min()) - 4),
                   min(args.width, int(xx.max()) + 5), min(args.height, int(yy.max()) + 5))
        result["crop_xyxy"] = list(box)
        for phase, captured in zip(("before", "after"), frames):
            Image.fromarray(captured[name]).crop(box).save(args.output / f"{name}-{phase}-crop.png")
    (args.output / "metrics.json").write_text(json.dumps(report, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
