"""Compare the implemented offline encoder with the previous reference outputs."""
import argparse
from pathlib import Path
import numpy as np

from ai_service.engine import DinoEncoder


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--model-dir', required=True, type=Path)
    parser.add_argument('--reference-dir', required=True, type=Path)
    parser.add_argument('--device', default='cpu', choices=['cpu', 'cuda'])
    args = parser.parse_args()
    encoder = DinoEncoder(args.model_dir, args.reference_dir, args.device)
    reference = np.load(args.reference_dir / 'image-reference.npy')
    for i, name in enumerate(('box-synthetic.png', 'circle-synthetic.png')):
        actual = encoder.encode(args.reference_dir / name)
        difference = float(np.max(np.abs(actual - reference[i])))
        similarity = float(np.dot(actual, reference[i]))
        print(f'{name}: dimension={actual.size}, max_abs_diff={difference:.8f}, cosine={similarity:.8f}', flush=True)
        if not np.allclose(actual, reference[i], atol=2e-4, rtol=2e-4):
            raise SystemExit('reference vector mismatch')
    print('reference comparison passed')


if __name__ == '__main__':
    main()
