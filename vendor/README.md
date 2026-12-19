# Vendored libraries

| File | Project | Version | License | Source |
|---|---|---|---|---|
| doctest.h | doctest | 2.4.11 | MIT | https://raw.githubusercontent.com/doctest/doctest/v2.4.11/doctest/doctest.h |
| json.hpp | nlohmann/json | 3.11.2 | MIT | https://github.com/nlohmann/json/releases/tag/v3.11.2 (single_include/nlohmann/json.hpp) |
| miniz/miniz.c, miniz.h | miniz | 3.0.2 | MIT | https://github.com/richgel999/miniz/releases/tag/3.0.2 (miniz-3.0.2.zip, SHA-256 ada38db0b703a56d3dd6d57bf84a9c5d664921d870d8fea4db153979fb5332c5) |

All are committed. `python build.py fetch` downloads doctest.h again only when it is missing. Their SHA-256:
- doctest.h: 44faa038e9c3f9728efbda143748d01124ea0a27f4bf78f35a15d8fab2e039fb
- json.hpp: 665fa14b8af3837966949e8eb0052d583e2ac105d3438baba9951785512cf921
- miniz.c: 0fcdc9888cb3a29ca8f176bac087e5fe6c7258a6ab06b1c271c1e109a11d3740
- miniz.h: 295d1a0041aea09609598c0f1f35c1977ca05ad662acbadcfdaac44c140af37b

The hashes are of the files with LF line endings (byte-identical to upstream, and the form git stores).
A checkout made with `core.autocrlf=true` has CRLF line endings and other hashes.
