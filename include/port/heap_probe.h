// Heap damage finder for the emulated harness: walks the heap and remembers the tag.
#ifndef PORT_HEAP_PROBE_H
#define PORT_HEAP_PROBE_H
#ifdef PORT_QEMU
void heap_probe(const char *tag);
#define HEAP_PROBE(t) heap_probe(t)
#else
#define HEAP_PROBE(t) ((void)0)
#endif
#define HEAP_PROBE_JNI(t) ((void)0) // too slow under QEMU at every call
extern int heap_probe_gl; // set by game.c around the first frame
#ifdef PORT_QEMU
#define HEAP_PROBE_GL(t) do { if (heap_probe_gl) heap_probe(t); } while (0)
#else
#define HEAP_PROBE_GL(t) ((void)0)
#endif
#endif
