#!/usr/bin/env python3
"""Generate Phase 2 vision test fixtures (run from the repository root).

Outputs:
  tests/fixtures/models/tiny_dfine_contract.onnx
      A tiny ONNX graph with the same input/output contract as the exported
      D-FINE Nano model (images [1,3,64,64], orig_target_sizes [1,2] ->
      labels [1,4], boxes [1,4,4] xyxy in model-input pixels, scores [1,4]).
      Used by CI tests for OnnxRuntimeBackend, adapters and the simulate-video
      pipeline without shipping the 15 MB model.

  tests/fixtures/golden/dfine_nano_coco_v1/{labels.i64,boxes.f32,scores.f32,expected.json}
      Recorded D-FINE Nano output tensors for one deterministic letterboxed
      frame plus the reference-decoded expected detections. Generation needs
      models/dfine_nano.onnx (export it with tools/export_models.py first).
      Pass --video <path> to decode a real frame (e.g. OpenCV's sample
      vtest.avi, frame 40); without it a deterministic synthetic frame is used.

Dev-only dependencies: numpy, onnx, onnxruntime (matching the C++ runtime
version 1.32.0), opencv-python (only when --video is given).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
from pathlib import Path

import numpy as np

REPO_ROOT = Path(__file__).resolve().parents[1]
TINY_MODEL_PATH = REPO_ROOT / "tests" / "fixtures" / "models" / "tiny_dfine_contract.onnx"
GOLDEN_DIR = REPO_ROOT / "tests" / "fixtures" / "golden" / "dfine_nano_coco_v1"
DEFAULT_MODEL = REPO_ROOT / "models" / "dfine_nano.onnx"

CLASS_MAP = {0: "person", 1: "bicycle", 2: "car", 3: "motorcycle", 5: "bus", 7: "truck"}
CONFIDENCE_DEFAULT = 0.35
CONFIDENCE_BY_CLASS = {"person": 0.35, "truck": 0.40, "car": 0.40}
MIN_BOX_WIDTH_DEFAULT = 0.0
MIN_BOX_WIDTH_BY_CLASS = {"person": 0.012}

INPUT_SIZE = 640


def build_tiny_contract_model() -> None:
    import onnx
    from onnx import TensorProto, helper, numpy_helper

    labels = np.array([[0, 2, 0, 9]], dtype=np.int64)
    boxes = np.array(
        [[[16.0, 24.0, 48.0, 48.0], [24.0, 24.0, 56.0, 48.0], [2.0, 2.0, 20.0, 20.0],
          [10.0, 10.0, 50.0, 50.0]]],
        dtype=np.float32,
    )
    scores = np.array([[0.92, 0.55, 0.20, 0.99]], dtype=np.float32)

    graph = helper.make_graph(
        nodes=[
            helper.make_node("Identity", ["const_labels"], ["labels"]),
            helper.make_node("Identity", ["const_boxes"], ["boxes"]),
            helper.make_node("Identity", ["const_scores"], ["scores"]),
        ],
        name="tiny_dfine_contract",
        inputs=[
            helper.make_tensor_value_info("images", TensorProto.FLOAT, [1, 3, 64, 64]),
            helper.make_tensor_value_info("orig_target_sizes", TensorProto.INT64, [1, 2]),
        ],
        outputs=[
            helper.make_tensor_value_info("labels", TensorProto.INT64, [1, 4]),
            helper.make_tensor_value_info("boxes", TensorProto.FLOAT, [1, 4, 4]),
            helper.make_tensor_value_info("scores", TensorProto.FLOAT, [1, 4]),
        ],
        initializer=[
            numpy_helper.from_array(labels, "const_labels"),
            numpy_helper.from_array(boxes, "const_boxes"),
            numpy_helper.from_array(scores, "const_scores"),
        ],
    )
    model = helper.make_model(
        graph,
        producer_name="safe-sentinel-tests",
        ir_version=8,
        opset_imports=[helper.make_opsetid("", 16)],
    )
    onnx.checker.check_model(model)
    TINY_MODEL_PATH.parent.mkdir(parents=True, exist_ok=True)
    onnx.save(model, str(TINY_MODEL_PATH))

    import onnxruntime as ort

    session = ort.InferenceSession(str(TINY_MODEL_PATH), providers=["CPUExecutionProvider"])
    out = session.run(
        None,
        {
            "images": np.zeros((1, 3, 64, 64), dtype=np.float32),
            "orig_target_sizes": np.array([[64, 64]], dtype=np.int64),
        },
    )
    assert out[0][0].tolist() == [0, 2, 0, 9]
    assert np.allclose(out[2][0], [0.92, 0.55, 0.20, 0.99], atol=1e-6)
    assert np.allclose(out[1][0, 0], [16.0, 24.0, 48.0, 48.0])
    print(f"wrote {TINY_MODEL_PATH.relative_to(REPO_ROOT)}")


def source_frame(video: str | None, frame_index: int) -> np.ndarray:
    if video:
        import cv2

        capture = cv2.VideoCapture(video)
        frame = None
        for _ in range(frame_index + 1):
            ok, frame = capture.read()
            if not ok:
                raise SystemExit(f"cannot read frame {frame_index} from {video}")
        capture.release()
        return frame
    # Deterministic synthetic BGR frame: gradient background with blocks.
    height, width = 576, 768
    yy, xx = np.mgrid[0:height, 0:width]
    frame = np.zeros((height, width, 3), dtype=np.uint8)
    frame[..., 0] = (40 + (xx * 120) // width).astype(np.uint8)
    frame[..., 1] = (60 + (yy * 100) // height).astype(np.uint8)
    frame[..., 2] = 90
    frame[200:420, 260:360] = (30, 60, 200)
    frame[260:400, 420:520] = (200, 180, 40)
    return frame


def letterbox_bgr_to_nchw_rgb(frame: np.ndarray) -> tuple[np.ndarray, dict]:
    import cv2

    height, width = frame.shape[:2]
    scale = min(INPUT_SIZE / width, INPUT_SIZE / height)
    scaled_w = max(1, int(round(width * scale)))
    scaled_h = max(1, int(round(height * scale)))
    resized = cv2.resize(frame, (scaled_w, scaled_h), interpolation=cv2.INTER_LINEAR)
    canvas = np.full((INPUT_SIZE, INPUT_SIZE, 3), 114, dtype=np.uint8)
    pad_x = (INPUT_SIZE - scaled_w) // 2
    pad_y = (INPUT_SIZE - scaled_h) // 2
    canvas[pad_y : pad_y + scaled_h, pad_x : pad_x + scaled_w] = resized
    rgb = cv2.cvtColor(canvas, cv2.COLOR_BGR2RGB).astype(np.float32) / 255.0
    tensor = np.transpose(rgb, (2, 0, 1))[None, ...].astype(np.float32)
    meta = {
        "source_width": width,
        "source_height": height,
        "input_width": INPUT_SIZE,
        "input_height": INPUT_SIZE,
        "scale": scale,
        "pad_x": pad_x,
        "pad_y": pad_y,
    }
    return tensor, meta


def reference_decode(
    labels: np.ndarray, boxes: np.ndarray, scores: np.ndarray, meta: dict
) -> list[dict]:
    detections: list[dict] = []
    for index in range(labels.shape[0]):
        class_id = int(labels[index])
        class_name = CLASS_MAP.get(class_id)
        if class_name is None:
            continue
        score = float(scores[index])
        threshold = CONFIDENCE_BY_CLASS.get(class_name, CONFIDENCE_DEFAULT)
        if not np.isfinite(score) or score < threshold:
            continue
        x1, y1, x2, y2 = [float(v) for v in boxes[index]]
        if not all(np.isfinite(v) for v in (x1, y1, x2, y2)):
            continue
        x1_n = min(1.0, max(0.0, ((x1 - meta["pad_x"]) / meta["scale"]) / meta["source_width"]))
        x2_n = min(1.0, max(0.0, ((x2 - meta["pad_x"]) / meta["scale"]) / meta["source_width"]))
        y1_n = min(1.0, max(0.0, ((y1 - meta["pad_y"]) / meta["scale"]) / meta["source_height"]))
        y2_n = min(1.0, max(0.0, ((y2 - meta["pad_y"]) / meta["scale"]) / meta["source_height"]))
        if x2_n <= x1_n or y2_n <= y1_n:
            continue
        min_width = MIN_BOX_WIDTH_BY_CLASS.get(class_name, MIN_BOX_WIDTH_DEFAULT)
        if (x2_n - x1_n) < min_width:
            continue
        detections.append(
            {
                "class_id": class_id,
                "class_name": class_name,
                "score": score,
                "x1": x1_n,
                "y1": y1_n,
                "x2": x2_n,
                "y2": y2_n,
                "anchor_x": (x1_n + x2_n) / 2.0,
                "anchor_y": y2_n,
            }
        )
    detections.sort(key=lambda item: item["score"], reverse=True)
    return detections


def generate_golden(model_path: Path, video: str | None, frame_index: int) -> None:
    if not model_path.exists():
        print(f"skip golden tensors: {model_path} not found (run tools/export_models.py)")
        return
    import onnxruntime as ort

    frame = source_frame(video, frame_index)
    tensor, meta = letterbox_bgr_to_nchw_rgb(frame)
    session = ort.InferenceSession(str(model_path), providers=["CPUExecutionProvider"])
    labels, boxes, scores = session.run(
        None,
        {
            "images": tensor,
            "orig_target_sizes": np.array(
                [[meta["input_width"], meta["input_height"]]], dtype=np.int64
            ),
        },
    )
    labels = np.asarray(labels[0], dtype=np.int64)
    boxes = np.asarray(boxes[0], dtype=np.float32)
    scores = np.asarray(scores[0], dtype=np.float32)
    expected = reference_decode(labels, boxes, scores, meta)

    GOLDEN_DIR.mkdir(parents=True, exist_ok=True)
    (GOLDEN_DIR / "labels.i64").write_bytes(labels.astype("<i8").tobytes())
    (GOLDEN_DIR / "boxes.f32").write_bytes(boxes.astype("<f4").tobytes())
    (GOLDEN_DIR / "scores.f32").write_bytes(scores.astype("<f4").tobytes())
    document = {
        "model_id": "dfine_nano_coco_v1",
        "model_sha256": hashlib.sha256(model_path.read_bytes()).hexdigest(),
        "generator": "tools/generate_vision_fixtures.py",
        "source_frame": (
            f"frame {frame_index} of {video}" if video else "deterministic synthetic frame"
        ),
        "preprocess": meta,
        "settings": {
            "class_map": {str(k): v for k, v in CLASS_MAP.items()},
            "confidence_default": CONFIDENCE_DEFAULT,
            "confidence_by_class": CONFIDENCE_BY_CLASS,
            "min_box_width_default": MIN_BOX_WIDTH_DEFAULT,
            "min_box_width_by_class": MIN_BOX_WIDTH_BY_CLASS,
        },
        "expected": expected,
    }
    (GOLDEN_DIR / "expected.json").write_text(json.dumps(document, indent=2) + "\n")
    print(
        f"wrote {GOLDEN_DIR.relative_to(REPO_ROOT)} "
        f"({len(expected)} expected detections from {meta['source_width']}x{meta['source_height']})"
    )


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model", type=Path, default=DEFAULT_MODEL)
    parser.add_argument("--video", default=None)
    parser.add_argument("--frame", type=int, default=40)
    args = parser.parse_args()
    build_tiny_contract_model()
    generate_golden(args.model, args.video, args.frame)


if __name__ == "__main__":
    main()
