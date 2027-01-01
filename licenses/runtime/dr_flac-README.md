# dr_flac decoder

The [runtime reader](../../runtime/src/iop/vendor/dr_flac.h)
derives from [dr_flac 0.13.5 at c2d31fed](https://github.com/mackron/dr_libs/blob/c2d31fed078120f67263fd36237c0dcaae6bc07b/dr_flac.h).

- Original SHA-256 `bd569c910a7c465e481fd50af84e2871e81e2154e30ac510d98f953cc0d5a546`
- Runtime SHA-256 `c78cf998ac00b95ca1d2d37118979f65ca5128321ad93732bca7c9ad899139a8`

The catalog admits 16- or 24-bit stereo FLAC at 48 kHz with a known sample count.
Decode and seek validate each frame with the same header and CRC parser. Scalar,
SSE2 and NEON write PCM16 directly, rounding PCM24 to nearest even. Wide LPC
prediction remains available when the coefficients require it.

Use the upstream MIT-0 option. The header preserves both license notices. [LICENSE](dr_flac-LICENSE.txt)
