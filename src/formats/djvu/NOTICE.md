# DjVu decoder sources

The ZP, BZZ, JB2 and IW44 C++ decoding code adapts selected MIT production
algorithms from djvu-rs 0.46.0 by Lev Matyushkin, pinned at
[`c8e86c93214f9f10093c2c696945cfef0c9e500d`](https://github.com/matyushkin/djvu-rs/tree/c8e86c93214f9f10093c2c696945cfef0c9e500d).
Container, directory, palette and outline layouts also use that revision's
production parsers and the public DjVu format specification. The complete
upstream MIT notice is retained at `licenses/djvu-rs-LICENSE.txt` in Reader's
source tree and binary distributions. Retain both this attribution and that
notice with copies of these portions.

Selected references: djvu-zp `lib.rs` and `tables.rs`; djvu-bzz `decode.rs`;
djvu-jb2 production decode modules; djvu-bitmap packed-pixel representation;
djvu-iw44 `image.rs`, `plane.rs`, `tables.rs`, `color.rs` and `wavelet.rs`;
the root crate's production INFO, DIRM, FGbz and NAVM parsing code. The selected
upstream implementation states that it was written from public specifications;
this attribution is not a legal certification of all upstream material.

No upstream tests, encoders, probes, examples or corpus are included. In
particular, the upstream IW44 test module contains separately attributed
reference transforms; those are not used here. No code from DjVuLibre or the
rejected djvudec candidate is part of this component. The build compiles the
retained C++ source directly; it does not need Rust, Cargo, Bun, JavaScript or an
external document converter.

The committed original DjVu sample is data made from Reader's own geometric
artwork. Its ordinary tests read those bytes and do not invoke the offline
fixture producer or differential reference tools. Tool-only licenses do not
replace or alter the licenses of Reader or its selected code components.
