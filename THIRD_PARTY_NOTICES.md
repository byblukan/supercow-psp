# Third-party notices

The project's own source code is released under the MIT License (see `LICENSE`).
The following third-party components are included or adapted in this repository
and remain under their respective licenses.

## libmspack (LGPL-2.1)

Files under `tools/lzx/mspack/` are vendored headers from
[libmspack](https://github.com/kyz/libmspack) by Stuart Caie, licensed under the
GNU Lesser General Public License, version 2.1 (LGPL-2.1).

`tools/lzx/lzxd_xnb.c` is a modified copy of libmspack's `lzxd.c` and is
likewise distributed under LGPL-2.1. The full license text is in
`tools/lzx/COPYING.LGPL-2.1`.

## extract360.py (BSD-2-Clause)

`tools/extract_xbox360.py` is a Python 3 port based on extract360.py by
Rene Ladan. The original block-reading algorithm comes from wxPirs.

```
Copyright (c) 2007, 2008, Rene Ladan
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

## External tools and libraries (not bundled)

Build-time tools invoked by the scripts are installed separately and keep their
own licenses: PSPSDK, GCC, Python/Pillow, FFmpeg, and atracdenc (downloaded and
built into the ignored `tools/.cache/` directory by `tools/build_xmb.py`).
