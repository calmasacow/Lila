# NeDO training data provenance

Everything the NeDO solver weights (`resources/models/nedo.lilanet`) are trained on, and what they are not trained on. Only the weights ship. Raw or converted data never goes into this repository or a Lila distribution.

## Body motion

- CMU Graphics Lab Motion Capture Database and the ACCAD Open Motion Project, as already cleared for the auto-poser: terms, local copies and the conversion to 19 canonical joint positions are recorded in `tools/autopose/DATA-PROVENANCE.md` (`X:\LilaData\mocap`, converted by `tools/autopose/prepare.py` to `X:\LilaData\autopose\poses.npz`).
- Every 20th clip is held out for evaluation (`tools/nedo/evaluate.py`).
- AMASS and its SMPL bodies are not used.

## Bodies

- Tailor's own mannequin (`extensions/Tailor/Mannequin.cpp`), rebuilt in `tools/nedo/body.py` in three sizes (regular 180 cm, petite 158 cm, broad 188 cm) and skinned to the mocap joints. No scanned or third-party body model.

## Garments

- Tailor blocks draped on those mannequins by Lila itself (`tools/nedo/make_garments.py` with `tailorExportSimData`): tops, dresses, trousers, skirts, onesies, jumpsuits, overalls, cloaks, capes, ponchos, tabards, hoods and socks, each with a random Tailor fabric preset and particle distance, in placed and draped states.
- No HOOD, ContourCraft or VTO-Dataset garment is used.

## Code

- The network architecture, the contact energies and the collision detection used while training come from the reference implementation at https://github.com/zhojyu/nedo (Apache-2.0). The trainer imports that checkout for detection and contact kernels; the architecture is ported in `tools/nedo/network.py` and `src/nedo/Network.cpp`.
- The authors' checkpoint (trained on SMPL/AMASS bodies and HOOD, ContourCraft and VTO-Dataset garments, non-commercial terms) is never loaded by the trainer, never used to initialise or distil Lila's weights, and never committed. It was used only privately to compare against.

## Shipped weights

`resources/models/nedo.lilanet`, trained with `tools/nedo/train.py` (Muon, learning rate 1e-4, per-instance gradient normalisation after the update, horizon curriculum to 128 steps, 15% free-falling or hanging garments) on the data above only. Step count and held-out scores are recorded in the stage plan.
