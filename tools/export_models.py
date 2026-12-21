#!/usr/bin/env python3
"""Offline export of the default D-FINE Nano detector to ONNX (dev-side tool).

This script is intentionally outside the production build. It:

1. Checks out the pinned D-FINE source revision (or validates an existing clone).
2. Downloads/validates the Apache-2.0 D-FINE Nano COCO checkpoint by SHA-256.
3. Exports a fixed-batch (N=1) ONNX graph (opset 16) with the deploy
   postprocessor (labels, boxes, scores) fused into the graph.
4. Validates the artifact with onnx.checker and ONNX Runtime.
5. Writes ``models/manifest.json`` and the tensor-metadata fixture
   ``tests/fixtures/model_meta/<model_id>.json`` with the ONNX SHA-256.

Dev dependencies (see SYSTEM_ARCHITECTURE_AND_PLAN.md Section 15.2):
    Python 3.10+, git, torch, torchvision, onnx, onnxruntime, numpy,
    plus D-FINE's own requirements (PyYAML, tensorboard, loguru, calflops,
    faster-coco-eval, transformers). CPU-only wheels are sufficient.

Usage:
    python tools/export_models.py
    python tools/export_models.py --dfine-dir <clone> --checkpoint <file>
    python tools/export_models.py --skip-export   # regenerate metadata only
"""

from __future__ import annotations

import argparse
import datetime as _dt
import hashlib
import json
import os
import shutil
import subprocess
import sys
import urllib.request
from pathlib import Path

MODEL_ID = "dfine_nano_coco_v1"
MODEL_FAMILY = "dfine"
MODEL_FILE = "dfine_nano.onnx"
EXPORT_TOOL = "tools/export_models.py"
EXPORT_TOOL_VERSION = "1.0.0"

DFINE_REPO_URL = "https://github.com/Peterande/D-FINE.git"
DFINE_REPO_COMMIT = "c09540b2475cc6eff45b1e1322bbb28eea19bb26"
DFINE_SOURCE_URL = "https://github.com/Peterande/D-FINE"
DFINE_LICENSE = "Apache-2.0"
DFINE_LICENSE_URL = "https://github.com/Peterande/D-FINE/blob/master/LICENSE"
DFINE_SOURCE_CONFIG = "configs/dfine/dfine_hgnetv2_n_coco.yml"

CHECKPOINT_URL = (
    "https://github.com/Peterande/storage/releases/download/dfinev1.0/"
    "dfine_n_coco.pth"
)
CHECKPOINT_SHA256 = (
    "41973938d2784d38a9836990d805b8392855ebf611aba55f0f7add90e110744c"
)
CHECKPOINT_FILE = "dfine_n_coco.pth"

INPUT_SIZE = [640, 640]
COLOR_ORDER = "rgb"
NORMALIZATION = "scale_0_1"
LAYOUT = "nchw"
DTYPE = "float32"
MAX_BATCH = 1
ONNX_OPSET = 16
INPUT_NAMES = ["images", "orig_target_sizes"]
OUTPUT_NAMES = ["labels", "boxes", "scores"]

# The six COCO classes mapped by configs/sentinel.example.json.
COCO_CLASS_MAP = {
    "0": "person",
    "1": "bicycle",
    "2": "car",
    "3": "motorcycle",
    "5": "bus",
    "7": "truck",
}

REPO_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_WORK_DIR = REPO_ROOT / "build" / "dfine_export"
DEFAULT_OUTPUT = REPO_ROOT / "models" / MODEL_FILE
MANIFEST_PATH = REPO_ROOT / "models" / "manifest.json"
MODEL_META_DIR = REPO_ROOT / "tests" / "fixtures" / "model_meta"


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run_checked(args: list[str], cwd: Path | None = None) -> None:
    subprocess.run(args, cwd=str(cwd) if cwd else None, check=True)


def ensure_source(source_dir: Path) -> None:
    if (source_dir / ".git").exists():
        head = subprocess.check_output(
            ["git", "-C", str(source_dir), "rev-parse", "HEAD"], text=True
        ).strip()
        if head != DFINE_REPO_COMMIT:
            raise SystemExit(
                f"{source_dir} is at {head}, expected pinned commit "
                f"{DFINE_REPO_COMMIT}. Pass --dfine-dir pointing at a clone of "
                f"the pinned revision."
            )
        return

    if source_dir.exists() and any(source_dir.iterdir()):
        raise SystemExit(
            f"{source_dir} exists but is not a git checkout. Remove it or pass --dfine-dir."
        )

    print(f"[export] cloning D-FINE {DFINE_REPO_COMMIT} into {source_dir}")
    source_dir.mkdir(parents=True, exist_ok=True)
    run_checked(["git", "init", "-q"], cwd=source_dir)
    run_checked(["git", "remote", "add", "origin", DFINE_REPO_URL], cwd=source_dir)
    run_checked(
        ["git", "fetch", "--depth", "1", "origin", DFINE_REPO_COMMIT], cwd=source_dir
    )
    run_checked(["git", "checkout", "--detach", "-q", "FETCH_HEAD"], cwd=source_dir)


def ensure_checkpoint(checkpoint: Path) -> None:
    if not checkpoint.exists():
        checkpoint.parent.mkdir(parents=True, exist_ok=True)
        print(f"[export] downloading checkpoint {CHECKPOINT_URL}")
        with urllib.request.urlopen(CHECKPOINT_URL, timeout=300) as response:
            with checkpoint.open("wb") as target:
                shutil.copyfileobj(response, target)

    digest = sha256_file(checkpoint)
    if digest != CHECKPOINT_SHA256:
        raise SystemExit(
            f"checkpoint sha256 mismatch for {checkpoint}: expected "
            f"{CHECKPOINT_SHA256}, got {digest}"
        )


def export_onnx(source_dir: Path, checkpoint: Path, output: Path) -> None:
    sys.path.insert(0, str(source_dir))
    try:
        import torch
        import torch.nn as nn
        from src.core import YAMLConfig
    except ImportError as exc:  # pragma: no cover - dev-side dependency error
        raise SystemExit(f"missing export dependency: {exc}") from exc

    config_path = source_dir / DFINE_SOURCE_CONFIG
    cfg = YAMLConfig(str(config_path), resume=str(checkpoint))

    if "HGNetv2" in cfg.yaml_cfg:
        cfg.yaml_cfg["HGNetv2"]["pretrained"] = False

    # SHA-256 was verified by ensure_checkpoint before unpickling.
    loaded = torch.load(str(checkpoint), map_location="cpu", weights_only=False)
    state = loaded["ema"]["module"] if "ema" in loaded else loaded["model"]
    cfg.model.load_state_dict(state)

    class DeployModel(nn.Module):
        def __init__(self) -> None:
            super().__init__()
            self.model = cfg.model.deploy()
            self.postprocessor = cfg.postprocessor.deploy()

        def forward(self, images: torch.Tensor, orig_target_sizes: torch.Tensor):
            return self.postprocessor(self.model(images), orig_target_sizes)

    model = DeployModel().eval()
    dummy_images = torch.zeros(MAX_BATCH, 3, INPUT_SIZE[1], INPUT_SIZE[0])
    dummy_sizes = torch.full((MAX_BATCH, 2), INPUT_SIZE[0], dtype=torch.int64)

    with torch.no_grad():
        probe = model(dummy_images, dummy_sizes)
    probe_shapes = [tuple(t.shape) for t in probe]
    expected_shapes = [
        (MAX_BATCH, 300),
        (MAX_BATCH, 300, 4),
        (MAX_BATCH, 300),
    ]
    if probe_shapes != expected_shapes:
        raise SystemExit(f"unexpected export output shapes: {probe_shapes}")

    output.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = output.with_name(output.name + ".tmp")
    print(f"[export] exporting ONNX (opset {ONNX_OPSET}, batch {MAX_BATCH}) -> {output}")
    torch.onnx.export(
        model,
        (dummy_images, dummy_sizes),
        str(tmp_path),
        input_names=INPUT_NAMES,
        output_names=OUTPUT_NAMES,
        opset_version=ONNX_OPSET,
        do_constant_folding=True,
        dynamo=False,
    )
    os.replace(tmp_path, output)


def inspect_graph(onnx_path: Path) -> dict:
    import onnx

    model = onnx.load(str(onnx_path))
    onnx.checker.check_model(model)

    def tensor_dtype(elem_type: int) -> str:
        return onnx.helper.tensor_dtype_to_np_dtype(elem_type).name

    def declared_shape(value_info) -> list:
        dims = []
        for dim in value_info.type.tensor_type.shape.dim:
            dims.append(dim.dim_param if dim.dim_param else dim.dim_value)
        return dims

    return {
        "ir_version": int(model.ir_version),
        "opset_import": [
            {"domain": entry.domain, "version": int(entry.version)}
            for entry in model.opset_import
        ],
        "producer": {"name": model.producer_name, "version": model.producer_version},
        "inputs": [
            {
                "name": vi.name,
                "dtype": tensor_dtype(vi.type.tensor_type.elem_type),
                "onnx_declared_shape": declared_shape(vi),
            }
            for vi in model.graph.input
        ],
        "outputs": [
            {
                "name": vi.name,
                "dtype": tensor_dtype(vi.type.tensor_type.elem_type),
                "onnx_declared_shape": declared_shape(vi),
            }
            for vi in model.graph.output
        ],
    }


def validate_runtime(onnx_path: Path) -> dict:
    import numpy as np
    import onnxruntime as ort

    session = ort.InferenceSession(str(onnx_path), providers=["CPUExecutionProvider"])

    input_specs = {
        item.name: (list(item.shape), item.type) for item in session.get_inputs()
    }
    if sorted(input_specs) != sorted(INPUT_NAMES):
        raise SystemExit(f"unexpected ONNX inputs: {sorted(input_specs)}")
    if input_specs["images"] != ([MAX_BATCH, 3, INPUT_SIZE[1], INPUT_SIZE[0]], "tensor(float)"):
        raise SystemExit(f"unexpected images input: {input_specs['images']}")
    if input_specs["orig_target_sizes"] != ([MAX_BATCH, 2], "tensor(int64)"):
        raise SystemExit(
            f"unexpected orig_target_sizes input: {input_specs['orig_target_sizes']}"
        )

    rng = np.random.default_rng(0)
    feed = {
        "images": rng.random(
            (MAX_BATCH, 3, INPUT_SIZE[1], INPUT_SIZE[0]), dtype=np.float32
        ),
        "orig_target_sizes": np.full((MAX_BATCH, 2), INPUT_SIZE[0], dtype=np.int64),
    }
    arrays = session.run(None, feed)
    output_names = [item.name for item in session.get_outputs()]
    if output_names != OUTPUT_NAMES:
        raise SystemExit(f"unexpected ONNX outputs: {output_names}")

    runtime_outputs = {}
    for name, array in zip(output_names, arrays):
        if not bool(np.isfinite(array).all()):
            raise SystemExit(f"non-finite values in output '{name}'")
        runtime_outputs[name] = {
            "shape": [int(v) for v in array.shape],
            "dtype": str(array.dtype),
        }

    if runtime_outputs["labels"]["shape"] != [MAX_BATCH, 300]:
        raise SystemExit(f"unexpected labels shape: {runtime_outputs['labels']}")
    if runtime_outputs["boxes"]["shape"] != [MAX_BATCH, 300, 4]:
        raise SystemExit(f"unexpected boxes shape: {runtime_outputs['boxes']}")
    if runtime_outputs["scores"]["shape"] != [MAX_BATCH, 300]:
        raise SystemExit(f"unexpected scores shape: {runtime_outputs['scores']}")

    scores = arrays[output_names.index("scores")]
    labels = arrays[output_names.index("labels")]
    if float(scores.min()) < 0.0 or float(scores.max()) > 1.0:
        raise SystemExit("scores outside [0,1]")
    if int(labels.min()) < 0 or int(labels.max()) >= 80:
        raise SystemExit("labels outside COCO 0..79")

    return {
        "onnxruntime_version": ort.__version__,
        "outputs": runtime_outputs,
    }


def write_json(path: Path, document: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    text = json.dumps(document, indent=2, ensure_ascii=False) + "\n"
    tmp_path = path.with_name(path.name + ".tmp")
    tmp_path.write_text(text, encoding="utf-8", newline="\n")
    os.replace(tmp_path, path)


def load_manifest() -> dict:
    if not MANIFEST_PATH.exists():
        return {"schema_version": "1.0", "models": []}
    manifest = json.loads(MANIFEST_PATH.read_text(encoding="utf-8"))
    if manifest.get("schema_version") != "1.0" or not isinstance(
        manifest.get("models"), list
    ):
        raise SystemExit(f"invalid manifest structure in {MANIFEST_PATH}")
    return manifest


def update_manifest(onnx_sha256: str, onnx_size: int) -> None:
    manifest = load_manifest()
    existing = next(
        (m for m in manifest["models"] if isinstance(m, dict) and m.get("id") == MODEL_ID),
        None,
    )

    export_date = _dt.datetime.now(_dt.timezone.utc).strftime("%Y-%m-%d")
    if existing and existing.get("sha256") == onnx_sha256 and existing.get("export_date"):
        export_date = str(existing["export_date"])

    entry = {
        "id": MODEL_ID,
        "family": MODEL_FAMILY,
        "file": MODEL_FILE,
        "sha256": onnx_sha256,
        "size_bytes": onnx_size,
        "input_name": INPUT_NAMES[0],
        "input_size": INPUT_SIZE,
        "color_order": COLOR_ORDER,
        "normalization": NORMALIZATION,
        "layout": LAYOUT,
        "dtype": DTYPE,
        "max_batch": MAX_BATCH,
        "license": DFINE_LICENSE,
        "license_url": DFINE_LICENSE_URL,
        "source_url": DFINE_SOURCE_URL,
        "source_revision": DFINE_REPO_COMMIT,
        "source_config": DFINE_SOURCE_CONFIG,
        "checkpoint": {
            "url": CHECKPOINT_URL,
            "sha256": CHECKPOINT_SHA256,
        },
        "export_tool": EXPORT_TOOL,
        "export_tool_version": EXPORT_TOOL_VERSION,
        "export_date": export_date,
        "validated_onnxruntime": _onnxruntime_version(),
        "onnx_opset": ONNX_OPSET,
        "class_map": COCO_CLASS_MAP,
    }

    models = [
        m
        for m in manifest["models"]
        if not (isinstance(m, dict) and m.get("id") == MODEL_ID)
    ]
    models.append(entry)
    models.sort(key=lambda m: str(m.get("id", "")))
    manifest["models"] = models
    write_json(MANIFEST_PATH, manifest)


def _onnxruntime_version() -> str:
    import onnxruntime as ort

    return ort.__version__


def write_model_meta(
    onnx_sha256: str, onnx_size: int, graph: dict, runtime: dict
) -> None:
    def find(items: list[dict], name: str) -> dict:
        for item in items:
            if item["name"] == name:
                return item
        raise SystemExit(f"tensor '{name}' not found in ONNX graph")

    images_in = find(graph["inputs"], "images")
    sizes_in = find(graph["inputs"], "orig_target_sizes")
    labels_out = find(graph["outputs"], "labels")
    boxes_out = find(graph["outputs"], "boxes")
    scores_out = find(graph["outputs"], "scores")
    rt = runtime["outputs"]

    meta = {
        "model_id": MODEL_ID,
        "onnx_file": f"models/{MODEL_FILE}",
        "onnx_sha256": onnx_sha256,
        "onnx_size_bytes": onnx_size,
        "producer": graph["producer"],
        "ir_version": graph["ir_version"],
        "opset_import": graph["opset_import"],
        "inputs": [
            {
                "name": "images",
                "dtype": images_in["dtype"],
                "shape": [MAX_BATCH, 3, INPUT_SIZE[1], INPUT_SIZE[0]],
                "onnx_declared_shape": images_in["onnx_declared_shape"],
                "layout": "NCHW",
                "color_order": "RGB",
                "normalization": NORMALIZATION,
                "note": "float32 in [0,1]; BGR source frames converted to RGB before packing.",
            },
            {
                "name": "orig_target_sizes",
                "dtype": sizes_in["dtype"],
                "shape": [MAX_BATCH, 2],
                "onnx_declared_shape": sizes_in["onnx_declared_shape"],
                "order": ["width", "height"],
                "note": "Scales normalized cxcywh->xyxy boxes to model-input pixels.",
            },
        ],
        "outputs": [
            {
                "name": "labels",
                "dtype": labels_out["dtype"],
                "shape": rt["labels"]["shape"],
                "onnx_declared_shape": labels_out["onnx_declared_shape"],
                "note": "Top-300 COCO class ids 0..79; map through class_map, drop unknown ids.",
            },
            {
                "name": "boxes",
                "dtype": boxes_out["dtype"],
                "shape": rt["boxes"]["shape"],
                "onnx_declared_shape": boxes_out["onnx_declared_shape"],
                "format": "xyxy",
                "frame": "model input pixels",
                "note": "Undo letterbox: x_norm=((x-pad_x)/scale)/width, y_norm=((y-pad_y)/scale)/height; clamp [0,1].",
            },
            {
                "name": "scores",
                "dtype": scores_out["dtype"],
                "shape": rt["scores"]["shape"],
                "onnx_declared_shape": scores_out["onnx_declared_shape"],
                "note": "Sigmoid confidence aligned with labels/boxes; descending top-300, NMS-free.",
            },
        ],
        "runtime": {
            "validated_onnxruntime": runtime["onnxruntime_version"],
            "supported_batch_sizes": [MAX_BATCH],
            "nms_free": True,
        },
    }
    write_json(MODEL_META_DIR / f"{MODEL_ID}.json", meta)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--work-dir",
        type=Path,
        default=DEFAULT_WORK_DIR,
        help="download/clone cache (default: build/dfine_export)",
    )
    parser.add_argument(
        "--dfine-dir",
        type=Path,
        default=None,
        help="existing D-FINE checkout at the pinned revision",
    )
    parser.add_argument(
        "--checkpoint",
        type=Path,
        default=None,
        help="existing dfine_n_coco.pth (SHA-256 verified)",
    )
    parser.add_argument(
        "--output",
        type=Path,
        default=DEFAULT_OUTPUT,
        help="ONNX artifact path (default: models/dfine_nano.onnx)",
    )
    parser.add_argument(
        "--skip-export",
        action="store_true",
        help="reuse --output and only verify + regenerate manifest/fixture",
    )
    args = parser.parse_args()

    work_dir: Path = args.work_dir
    source_dir: Path = args.dfine_dir or (work_dir / "D-FINE")
    checkpoint: Path = args.checkpoint or (work_dir / CHECKPOINT_FILE)
    output: Path = args.output

    if not args.skip_export:
        ensure_source(source_dir)
        ensure_checkpoint(checkpoint)
        export_onnx(source_dir, checkpoint, output)
    elif not output.exists():
        raise SystemExit(f"--skip-export requires an existing ONNX at {output}")

    print(f"[export] validating {output}")
    graph = inspect_graph(output)
    runtime = validate_runtime(output)
    onnx_sha256 = sha256_file(output)
    onnx_size = output.stat().st_size

    update_manifest(onnx_sha256, onnx_size)
    write_model_meta(onnx_sha256, onnx_size, graph, runtime)

    print(f"[export] model id:  {MODEL_ID}")
    print(f"[export] sha256:    {onnx_sha256}")
    print(f"[export] size:      {onnx_size} bytes")
    print(f"[export] onnxruntime {runtime['onnxruntime_version']} validated batch={MAX_BATCH}")
    print(f"[export] manifest:  {MANIFEST_PATH}")
    print(f"[export] meta:      {MODEL_META_DIR / (MODEL_ID + '.json')}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
