# nalloc

Nano Allocator is a planned high-performance C/C++ allocator built around
fixed virtual-address geometry, out-of-band metadata, thread-owned slabs, and
metadata-only remote frees.

The repository is currently in its architecture phase. No allocator has been
implemented yet.

Start with:

- [Architecture](docs/architecture.md)
- [Implementation roadmap](docs/roadmap.md)

The design is a benchmarkable hypothesis, not a performance claim. In
particular, it must demonstrate that its deliberately constrained geometry and
ownership model can approach state-of-the-art small-allocation throughput while
using less resident metadata and maintaining denser payload pages.
