# How linux-refs was made: the clean-room process

Microsoft does not publish the ReFS on-disk format. linux-refs reads it
from a format specification written for this project in a clean-room
process, so that no Microsoft code, and no code of other ReFS projects,
could find its way into linux-refs. The aim is interoperability: reading
volumes that Windows wrote, on Linux. The rules are part of the project's
constitution (Principles IV and V).

## Two tracks

The work was split into two tracks, run as separate working sessions, each
with its own workspace and its own rules.

**The reverse-engineering track** studied the format and wrote down facts.
Its sources:

- volumes made by Windows in a scripted lab, and the differences between
  volumes before and after a controlled change (88 numbered experiments);
- Microsoft's ReFS driver (`refs.sys`), analysed with its public symbols;
- public research and existing open-source ReFS tools.

Its only output into this repository is the format specification in
a private format specification (and the scripts of the image lab). Every fact
there is written in our own words, as tables and prose, never as code and
never as a paraphrase of decompiled code line by line.

**The implementation track** wrote all the code: the core, the tools, the
FUSE driver and the kernel driver. It worked only from the format
specification, the constitution and the feature specs.
It never read the reverse-engineering workspace, decompiled code, Microsoft
binaries or the source of other ReFS projects. It ran the open-source
refsprogs tools only as a black box, to compare outputs.

When the implementation track needed a fact that was missing or unclear,
it did not work it out itself: it asked in
a questions file kept with the specification, stopped that part of the
work, and the reverse-engineering track answered by extending the
specification. Until then the code refused the case.

## Every fact carries its evidence

Each fact has a stable identifier (`F-<AREA>-<NNN>`), the ReFS versions it
applies to, its evidence (lab volumes, experiment numbers, driver build and
function name, or a published source) and a confidence level:

| Level | Meaning |
|---|---|
| **V**, verified | confirmed on volumes made by Windows |
| **D**, driver-only | seen in the driver only |
| **H**, hypothesis | from a public source or a single observation |

Code paths that return data to the user rely only on verified facts. A
check runs in the release gate: every fact the code cites must be verified,
unless the code only uses it to refuse something
([TESTING.md](TESTING.md), section 1). For 1.0.0: 197 facts cited, 139
fully verified, 57 verified in the values seen on Windows volumes, 0
failures.

The code cites its facts by identifier, so every rule in the code can be
traced to the specification, and every fact to its evidence.

## What the repository does not contain

- No Microsoft code, binaries or symbol files, and no decompiled code.
- No disk images made by Windows: the lab images, their manifests and the
  lab that makes them stay private.
- No real data: every file name and file content in the tests and the lab
  data sets is invented.

## Test data from Windows, used as truth

Windows itself is the reference. Inside each lab VM, a script writes an
invented, seeded data set to a fresh ReFS volume and records a manifest of
what Windows reports: every path, size, SHA-256 of every stream,
attributes, timestamps and link counts. linux-refs is then tested against
that manifest, file by file, through every front end. The lab machines are
offline and never updated, so the volumes stay reproducible.
