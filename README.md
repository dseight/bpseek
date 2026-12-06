# bpseek

Bruteforce pattern seeking.

This is a small tool to search for repeating patterns in a binary files.

It is using a bruteforce algorithm that is trying all possible sizes of the
pattern, and choosing the one with the _mimimal Hamming weight per total bits_
ratio.

## Building

Build with:

    make -j$(getconf _NPROCESSORS_ONLN)

As of now, makefile tries to detect if you have openmp available. If you want
to disable that, build like so:

    make WITH_OPENMP=0 -j$(getconf _NPROCESSORS_ONLN)

## License

Licensed under MIT.
