# Third-party notices

This repository's own code is licensed under the PolyForm Noncommercial
License 1.0.0 ([LICENSE](LICENSE)). The parts below keep their own licences.

## Urban Recomp (SimCitySNESRecomp) -- MIT

`src/mm_video.c` is ported from Urban Recomp's `sc_video.c`.
`src/mm_launcher.c` is modelled on its `sc_launcher`. The pixel helpers in
`src/mm_renderer.c` -- colour through the live brightness table, a 4bpp tile
sample from live VRAM -- and its colour-window evaluation follow its
`sc_renderer.c`. Those parts keep their licence:

```
MIT License

Copyright (c) 2026 blackerking and the Urban Recomp contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## In the submodules

Neither is part of this repository's own code; each is checked out from its
own repository and carries its own licence.

- `snesrecomp/` -- the framework: PolyForm Noncommercial License 1.0.0,
  Copyright (c) 2026 Matthew Stanley. Its third-party components are listed
  in its `THIRD_PARTY_ATTRIBUTION.md`, among them stb_image
  (`third_party/stb/stb_image.h`, MIT or public domain), which
  `src/mm_png.c` compiles in to read replacement PNGs.
- `recomp-ui/` -- the shared launcher window: MIT, Copyright (c) 2026
  Matthew Stanley.
