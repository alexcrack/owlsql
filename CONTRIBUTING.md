# Contributing to OwlSql

Thank you for helping. Before your first pull request:

1. **Agree to the Contributor License Agreement.** Read [`CLA.md`](CLA.md) and write in the
   pull request: "I have read the OwlSql Contributor License Agreement (CLA.md), version 1.0, and
   I agree to it." You keep the copyright in your work; the agreement lets the project keep its
   licensing options open (decision 267), and promises that your contribution stays available
   under the GPL with the plugin exception.
2. **Read the design.** [`docs/architecture.md`](docs/architecture.md), the spec in
   [`docs/specs/`](docs/specs/) for the feature you're changing, and
   [`docs/decisions.md`](docs/decisions.md). A new design choice gets a new numbered row there.
3. **Follow the conventions.** One feature per pull request, based on `develop`; Conventional
   Commits; American spelling; `tools/format.sh` before committing; warnings are errors, and
   CI runs qmllint, clang-tidy and the tests. [`CLAUDE.md`](CLAUDE.md) lists the build and test
   commands.

New source files start with `// SPDX-License-Identifier: GPL-3.0-or-later`; contributions are
licensed under the GPL, version 3 or later, with the OwlSql Plugin Exception
([`LICENSE-EXCEPTION`](LICENSE-EXCEPTION)).
