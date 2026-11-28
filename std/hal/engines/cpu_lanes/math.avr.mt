// hal.engines.cpu_lanes on a part without f32 (docs/shader.md §12.5):
// none of math.mt's functions, which hold f32. A shader whose lanes are
// q<I,F> needs none of them; one that uses f32 is refused by the type of
// its bindings on such a part already.
