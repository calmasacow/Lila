# NeDO training data provenance

Everything the NeDO solver weights (`resources/models/nedo.lilanet`) are trained on, and what they are not trained on. Only the weights ship. Raw or converted data never goes into this repository or a Lila distribution.

## Body motion

- CMU Graphics Lab Motion Capture Database and the ACCAD Open Motion Project, as already cleared for the auto-poser: terms, local copies and the conversion to 19 canonical joint positions are recorded in `tools/autopose/DATA-PROVENANCE.md` (`X:\LilaData\mocap`, converted by `tools/autopose/prepare.py` to `X:\LilaData\autopose\poses.npz`).
- Every twentieth clip is held out for evaluation (`tools/nedo/evaluate.py`).
- AMASS and its SMPL bodies are not used.

## Bodies

- Tailor's own mannequin (`extensions/Tailor/Mannequin.cpp`), rebuilt in `tools/nedo/body.py` in three sizes (regular 180 cm, petite 158 cm, broad 188 cm) and skinned to the mocap joints. No scanned or third-party body model.

## Garments

- Tailor blocks draped on those mannequins by Lila itself (`tools/nedo/make_garments.py` with `tailorExportSimData`): tops, dresses, trousers, skirts, onesies, jumpsuits, overalls, cloaks, capes, ponchos, tabards, hoods and socks, each with a random Tailor fabric preset and particle distance, in placed and draped states.
- No HOOD, ContourCraft or VTO-Dataset garment is used.

## Generated shapes

- Soft solids are random boxes of tetrahedra made by `make_solid` in `tools/nedo/train.py`.
- Some falling garments drop onto boxes and spheres made by `make_prop` in the same file.

## Code

- The network architecture, the contact energies and the collision detection used while training come from the reference implementation at https://github.com/zhojyu/nedo (Apache-2.0). The trainer imports that checkout for detection and contact kernels; the architecture is ported in `tools/nedo/network.py` and `src/nedo/Network.cpp`.
- The authors' checkpoint (trained on SMPL/AMASS bodies and HOOD, ContourCraft and VTO-Dataset garments, non-commercial terms) is not committed, and Lila's weights never started from it or learned from it. It was loaded only for private comparison runs, such as scoring with `evaluate.py` and the C++ tests.

## Shipped weights

`resources/models/nedo.lilanet` is the checkpoint at 300,000 steps of `tools/nedo/train.py`, trained on the data above only. It ran as a chain of resumed runs on 2026-12-09, each resuming the last one's weights (runs in `X:\LilaData\nedo\runs`):

1. long2, long3 and long4 ran to 30,000 steps with `--optimizer muon --lr 1e-4 --norm next --scale-target 0 --free 0.15 --solids 0.05`.
2. rotsmoke and long7 ran to 70,000 steps with the same flags plus `--rotate 0.75 --crush 0.5 --props 0.5 --hang-points 0.5 --free-horizons 64,128,256`.
3. long9 ran to 300,000 steps with long7's flags and the learning rate on a cosine from 1e-4 down over its 230,000 steps.

On the held-out set (`evaluate.py`, 24 instances, 10 iterations) it removes a median 0.899 of the energy, with a median residual ratio of 0.057, and 1 instance diverges. The step count and the test results are recorded in the stage plan.
