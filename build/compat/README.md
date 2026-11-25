# build/compat

The tester compiles the upstream `archive_manager` sources without changing them. These headers stand in
for upstream headers that are not part of this repository. They are on the include path for every project
(see `build/Common.props`).

| File | Why |
|---|---|
| `boost/asio.hpp` | `archive_manager.h` includes it but never uses Boost.Asio. This file is empty. |
| `phoenix/define.h` | Upstream header that was not copied. It forwards to `include/phoenix/define_data.h` and `define_time.h`. |

`include/phoenix/define_time.h` also has a `PnxMediaTime::ToLocalTimeString()` added for `archive_manager.cc`,
because the copy in this repo was older than upstream. It is marked TODO.

When the real upstream `phoenix` headers are copied into `include/phoenix/`, delete `phoenix/define.h` here
and the TODO block in `define_time.h`.
