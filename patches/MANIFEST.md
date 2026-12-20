# Chromium patch manifest

Paths are relative to the Chromium src checkout. Each patch applies to its listed repository base independently.

| Repository | Base commit | Patch | Paths |
| --- | --- | --- | ---: |
| . | 2618d6374589d9c37d46949b0d3d19eca029e81a | [0001-chromium.patch](0001-chromium.patch) | 1013 |
| net/third_party/quiche/src | ac027f3065b8dcdf268386040785a5dc759f79a9 | [0008-net-third_party-quiche-src.patch](0008-net-third_party-quiche-src.patch) | 1 |
| third_party/angle | d1c0f87e4626e19a4803cda526afa7eeffbe109a | [0010-third_party-angle.patch](0010-third_party-angle.patch) | 252 |
| third_party/boringssl/src | 8f2554dc344d403fd6d628773d39637c323eb801 | [0014-third_party-boringssl-src.patch](0014-third_party-boringssl-src.patch) | 3 |
| third_party/content_analysis_sdk/src | 0a0e7ea516249e786d5a8884552bbd6e163d89cb | [0023-third_party-content_analysis_sdk-src.patch](0023-third_party-content_analysis_sdk-src.patch) | 2 |
| third_party/cpuinfo/src | 3ce3d87adef69f04e196e25b7f754028d12750c4 | [0025-third_party-cpuinfo-src.patch](0025-third_party-cpuinfo-src.patch) | 4 |
| third_party/dav1d/libdav1d | 4e3ab21fbbf84a4bd283ea27f96287fcd7c228c1 | [0031-third_party-dav1d-libdav1d.patch](0031-third_party-dav1d-libdav1d.patch) | 3 |
| third_party/dawn | 922930e3193753e58591f14a96ab116e5d630964 | [0032-third_party-dawn.patch](0032-third_party-dawn.patch) | 8 |
| third_party/ffmpeg | 53a707254426e7e01f2873eb8175def1b9e681ab | [0052-third_party-ffmpeg.patch](0052-third_party-ffmpeg.patch) | 2 |
| third_party/googletest/src | e882c36410197464e3429546e6a7d5e217bde51e | [0062-third_party-googletest-src.patch](0062-third_party-googletest-src.patch) | 1 |
| third_party/icu | d3c612f4414600bd06a68db89944df130b5bc248 | [0067-third_party-icu.patch](0067-third_party-icu.patch) | 6 |
| third_party/ink/src | bbbdbe3be2cf7717e88c6384689bfd698c3a9b46 | [0068-third_party-ink-src.patch](0068-third_party-ink-src.patch) | 1 |
| third_party/libaom/source/libaom | b98ccec5779f836f37e75a1baae1114dad44626e | [0076-third_party-libaom-source-libaom.patch](0076-third_party-libaom-source-libaom.patch) | 2 |
| third_party/libc++/src | 64f64c14ae2f4653af875bd172462a4c5e6afe18 | [0077-third_party-libc++-src.patch](0077-third_party-libc++-src.patch) | 3 |
| third_party/libvpx/source/libvpx | d3335af9e8ec27395f66206be08e786e3de05e60 | [0087-third_party-libvpx-source-libvpx.patch](0087-third_party-libvpx-source-libvpx.patch) | 1 |
| third_party/libwebp/src | 68dd1c3040d500f56fe7ffb754b1813fb64b5887 | [0089-third_party-libwebp-src.patch](0089-third_party-libwebp-src.patch) | 2 |
| third_party/pdfium | d87a8615e382cf84245e4634b4c43a44c3ae5cae | [0112-third_party-pdfium.patch](0112-third_party-pdfium.patch) | 1 |
| third_party/perfetto | 6fffac7ff1049fe42dd61c5b25141c237af22b38 | [0113-third_party-perfetto.patch](0113-third_party-perfetto.patch) | 1 |
| third_party/skia | e653351f4bbac3e46e93c00c5b0bffbc5270ce37 | [0126-third_party-skia.patch](0126-third_party-skia.patch) | 26 |
| third_party/sqlite/src | c1172ac3c91edb02a86ea9ce479ef5b5fe5c6f34 | [0137-third_party-sqlite-src.patch](0137-third_party-sqlite-src.patch) | 1 |
| third_party/swiftshader | 708e9e77773860bbb2ad9bb2d61b451de4b84e31 | [0138-third_party-swiftshader.patch](0138-third_party-swiftshader.patch) | 322 |
| third_party/vulkan-loader/src | 0b137080f608a1f99527f1b123424545f2d9ba49 | [0144-third_party-vulkan-loader-src.patch](0144-third_party-vulkan-loader-src.patch) | 3 |
| third_party/vulkan_memory_allocator | 82a9d47e4f9d91f0e32d2b6acd9714fcee1933a0 | [0148-third_party-vulkan_memory_allocator.patch](0148-third_party-vulkan_memory_allocator.patch) | 1 |
| third_party/webrtc | 075063e021711eeef8a8ae43a0e9664f0b9ab7dc | [0153-third_party-webrtc.patch](0153-third_party-webrtc.patch) | 13 |
| third_party/xnnpack/src | 82be86388c131862c3673c177d9dbcd5d3e3844d | [0155-third_party-xnnpack-src.patch](0155-third_party-xnnpack-src.patch) | 1 |
| v8 | d46f738f11ed162ceb8f8acf6a3373ce618e377e | [0157-v8.patch](0157-v8.patch) | 5 |

## Excluded working-tree files

The source export omits build products and vendored archives. This list also records excluded upstream binary deletions.

- ./chrome/app/etw_events/MSG00001.bin (generated or excluded file, status D)
- ./chrome/app/etw_events/chrome_events_winTEMP.BIN (generated or excluded file, status D)
- ./content/shell/browser/progwrp_64.zip (generated or excluded file)
- ./sandbox/win/wow_helper/wow_helper.exe (generated or excluded file)
- third_party/angle/modernie_d3d/x64/D3DCompiler_43.dll (generated or excluded file)
- third_party/angle/modernie_d3d/x86/D3DCompiler_43.dll (generated or excluded file)
