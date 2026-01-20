# evk_cd_accum_2ms

This sample application connects to a Prophesee camera (live or file replay), receives CD events, accumulates them in
2 ms windows, and outputs event coordinates plus an optional accumulation frame.

## Files added/changed

- `apps/evk_cd_accum_2ms/CMakeLists.txt`
- `apps/evk_cd_accum_2ms/main.cpp`
- `apps/evk_cd_accum_2ms/README.md`
- Top-level `CMakeLists.txt` (adds the app when `BUILD_SAMPLES=ON`)

## Build

From the repository root:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

The executable will be placed in `build/bin/evk_cd_accum_2ms` (or under `Release/` on MSVC).

## Run

Live camera (default):

```bash
./build/bin/evk_cd_accum_2ms --accum_us 2000 --show 1
```

Replay from file:

```bash
./build/bin/evk_cd_accum_2ms --input_file path/to/file.raw --accum_us 2000 --show 0
```

Save PNG frames (requires OpenCV):

```bash
./build/bin/evk_cd_accum_2ms --save_dir output_frames --show 0
```

Limit printed events per frame:

```bash
./build/bin/evk_cd_accum_2ms --max_print_events 500
```

## Output format

For each 2 ms window, stdout prints:

```
frame=<k> t0=<us> t1=<us> n_events=<N>
```

Then the event list (up to `--max_print_events`):

```
t=<us> x=<int> y=<int> p=<0/1>
```