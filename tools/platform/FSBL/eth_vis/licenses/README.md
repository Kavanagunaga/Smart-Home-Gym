E1 dependency licenses and provenance

- `../Drivers/STM32N6xx_HAL_Driver/LICENSE.txt`: existing matching ST HAL BSD 3-Clause license; the four imported ETH/ETH-ex files are unmodified at HAL revision `d88071ed0adc1991a5daed6f20ab311f80bb33b7`.
- `../Drivers/lan8742/LICENSE.md`: license supplied by pinned PHY component revision `9f365d062b3cfae33859acd50e5df932e815b76a`.
- `../Middlewares/lwip/COPYING` and `LICENSE.md`: files supplied by pinned ST lwIP revision `07680c8172fa5fc135adefa3f7711c14f4938dc9`.
- `ST_CLASSIC_LICENSE.md`: unmodified license matrix from the raw example's repository at `07d7c7a07865a0354e4ce271219669f3093f0ae5`. Its application-project entry identifies SLA0044. The new adapter credits the reference; retain its applicable notices when distributing it.

Only the selected networking dependencies and public lwIP headers are imported. References to other middleware in an upstream license matrix do not indicate that those libraries were included. `../DEPENDENCIES.json` records revisions and per-file hashes.
