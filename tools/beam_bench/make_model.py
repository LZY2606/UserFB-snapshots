"""Build a small, reproducible decoder-only model for local beam-search benchmarks.

Usage: python3 make_model.py <output_dir> [--seed N] [--vocab N] [--dim N] [--layers N]
"""
import argparse
import os
import sys
import types

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
SPECS = os.path.normpath(os.path.join(HERE, "..", "..", "python", "ctranslate2", "specs"))


def load_specs():
    # Import the spec modules without the compiled extension.
    pkg = types.ModuleType("ctranslate2")
    pkg.__path__ = [os.path.dirname(SPECS)]
    sys.modules["ctranslate2"] = pkg
    from ctranslate2.specs import transformer_spec, model_spec  # noqa: E402
    return transformer_spec, model_spec


def main():
    p = argparse.ArgumentParser()
    p.add_argument("output_dir")
    p.add_argument("--seed", type=int, default=1234)
    p.add_argument("--vocab", type=int, default=4000)
    p.add_argument("--dim", type=int, default=128)
    p.add_argument("--ffn", type=int, default=256)
    p.add_argument("--layers", type=int, default=2)
    p.add_argument("--heads", type=int, default=4)
    p.add_argument("--eos-bias", type=float, default=0.0)
    args = p.parse_args()

    transformer_spec, model_spec = load_specs()
    rng = np.random.default_rng(args.seed)
    spec = transformer_spec.TransformerDecoderModelSpec.from_config(
        args.layers, args.heads, pre_norm=True
    )
    d, f, v = args.dim, args.ffn, args.vocab

    def fill(s, name, value):
        if value is not None:
            return
        leaf = name.split("/")[-1]
        parent = name.split("/")[-2]
        obj = model_spec.index_spec(spec, "/".join(name.split("/")[:-1]))
        if leaf == "gamma":
            arr = np.ones(d, np.float32)
        elif leaf == "beta":
            arr = np.zeros(d, np.float32)
        elif parent == "embeddings":
            arr = rng.normal(0, 1.0, (v, d))
        elif parent == "projection":
            arr = rng.normal(0, 1.0 / np.sqrt(d), (v, d))
        elif "self_attention" in name and parent == "linear_0":
            arr = rng.normal(0, 1.0 / np.sqrt(d), (3 * d, d))
        elif "self_attention" in name and parent == "linear_1":
            arr = rng.normal(0, 1.0 / np.sqrt(d), (d, d))
        elif "ffn" in name and parent == "linear_0":
            arr = rng.normal(0, 1.0 / np.sqrt(d), (f, d))
        elif "ffn" in name and parent == "linear_1":
            arr = rng.normal(0, 1.0 / np.sqrt(f), (d, f))
        else:
            raise RuntimeError("unhandled variable " + name)
        setattr(obj, leaf, np.asarray(arr, dtype=np.float32))

    model_spec.visit_spec(spec, fill)
    bias = np.zeros(v, np.float32)
    bias[2] = args.eos_bias
    spec.decoder.projection.bias = bias
    vocab = ["<unk>", "<s>", "</s>"] + ["t%d" % i for i in range(v - 3)]
    spec.register_vocabulary(vocab)
    spec.validate()
    spec.optimize(quantization="float32")
    os.makedirs(args.output_dir, exist_ok=True)
    spec.save(args.output_dir)


if __name__ == "__main__":
    main()
