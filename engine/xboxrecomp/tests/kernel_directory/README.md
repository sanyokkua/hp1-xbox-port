# Directory query

A test for Windows; it does not build on a Mac. It calls the kernel function with ordinal 207 (`NtQueryDirectoryFile`) through a guest stack made
by the test: the ten arguments are taken off the stack, the search mask is translated, a listing goes on and starts again, `.` and `..` are left
out, and an unknown information class is refused. It needs no game files.
