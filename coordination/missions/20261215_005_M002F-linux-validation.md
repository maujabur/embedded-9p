# M002-F — Authorized Linux validation

Owner: 00i. Coordinator: 005. Executor: Codex. Decision D007.
Host: server. Exact clean implementation SHA: 65fa7619a1a0762ae2026511ecf674bb5c1cee83.

00i explicitly authorized runs A–F and the ten privileged operation categories in docs/linux-mount-m002.md at the pinned SHA. Preserve evidence and verify cleanup. No additional hardware, installation or network authorization.

Use a separate clean checkout/worktree at the pinned SHA. Read the pinned procedure in full; execute sequentially as non-root, using privilege only as documented. Stop on failure, uncertainty, ABORT or RESIDUE; do not improvise recovery. Record kernel, tools, pre/post mount and process state, module state, results and logs. No integration to main. Publish evidence and report on a separate validation branch, without changing implementation. Functional acceptance remains pending review.
