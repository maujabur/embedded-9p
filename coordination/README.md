# Collaboration protocol

GitHub is the shared project memory. AGENTS.md is mandatory; this directory records coordination, not product documentation.

- STATUS.md: current state, active assignments and blockers; maintained by coordination.
- DECISIONS.md: approved decisions and rationale; maintained by coordination.
- missions/: immutable dispatches, scope, acceptance criteria and authorization.
- reports/: execution and handoff reports.
- audits/: independent reviews of pinned revisions.
- proposals/: unapproved studies and alternatives.
- ../docs/results/: experimental evidence; ../docs/: product documentation.
- GitHub issues track tasks and link to these records; avoid duplicating entire missions.

## Naming and identity

Use YYYYMMDD-HHMM_agent_subject.md, UTC, lowercase descriptive subject. Record full timestamp with offset when known, author/role, mission or issue reference and baseline SHA in the document. Historical records with only a date may omit the time. The initial Codex audit filename uses 12:24 UTC, converted from owner-reported 09:24:52 São Paulo time (UTC-03:00). Preserve its original content.

## Dispatch and publication

Read AGENTS.md, STATUS.md, DECISIONS.md and the assigned mission. Inspect git status, branch, HEAD and remote changes. Do not overwrite user changes. Every agent may commit and push within its assigned scope. One implementation agent per shared scope; concurrent implementation requires coordinator-approved disjoint scopes and separate branches/worktrees. Audit publication is separate from changes to the audited object. Pin the audited SHA. Use unique report paths; never overwrite another agent's report. Corrections to published reports should be traceable.

Use scoped commits; stage explicit paths, inspect the staged diff, synchronize safely and push without force. Stop on conflicts or unexpected remote changes and coordinate. Never publish secrets, credentials or unrelated machine data. Authorization to publish does not override tool sandbox, hardware, privilege or environment restrictions.

## Mission lifecycle

Proposed → dispatched → in progress → reported → reviewed → accepted or returned. Only coordination dispatches and accepts work. Reports must state evidence, tests actually run, failures, limitations, exact implementation SHAs, CI status and next action. Link reports and issues. Do not treat a report or green CI as acceptance. STATUS and DECISIONS are coordinator-owned; agents may propose updates in their own reports.

## Templates

See README files in missions, reports, audits and proposals. Keep the workflow lightweight; no external orchestration service is required.
