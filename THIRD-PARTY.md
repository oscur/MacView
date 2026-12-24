# Sources

No third-party library is bundled. Apple does not document this protocol, so these were used as references:

- **zDesk**, MIT, (c) 2026 Andrew Chen, https://github.com/andrewtheguy/zdesk. Protocol notes, and the field
  values of the media offer and control messages in `src/media_proto.cpp` and `src/session.cpp`.
- **iShareScreen** protocol document, https://github.com/renegadelink/iShareScreen. Message layouts, as facts only;
  no code from that AGPL project was read or used.
- **Marionette**, Apache-2.0 (its protocol packages), (c) 2026 Turing Software, LLC, https://github.com/TuringSoftware/Marionette.
  Notes on the drag and file messages, as facts; two captured transfers are test data in `tests/vectors.h`.
- **OrchardScreen**, MIT, (c) 2026 shenxianovo, https://github.com/shenxianovo/OrchardScreen. Order and layout of the
  messages for a drop onto the Mac.
- **FFmpeg**, LGPL 2.1+, https://ffmpeg.org. `src/aac_tables.h` holds numeric tables fixed by ISO/IEC 14496-3,
  extracted from its source by `tools/gen_aac_tables.py`; its decoder was consulted to check window order and scale.
- **nv-codec-headers**, MIT, (c) NVIDIA. Structure layouts restated in `src/nvdec.cpp`.

The license texts are in `licenses/`. `src/aac_tables.h` stays under the LGPL; pass its source on with any copy of MacView.
MacView is not affiliated with or endorsed by Apple or NVIDIA.
