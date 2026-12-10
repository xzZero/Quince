# Resuming Quince roadmap work

Default flow (owner's choice, 2026-12-06, to keep token use low):

1. The main Claude session works through the phase plan one task at a time.
2. After each task, it commits the work, sets the task's row in `docs/roadmap/STATUS.md` to `done` with the commit hash, and pushes the `phase/*` branch.
3. One review runs at the end of each phase, before the PR.
4. Items that need the owner go to `docs/roadmap/HUMAN-QUEUE.md`.

## After a crash or cancel

1. Open the repo and ask Claude: "resume the Quince roadmap".
2. Claude reads `STATUS.md` and `git log`, then fixes the status of any task left `in_progress`:
   - If no commit exists for it, it goes back to `todo`.
   - If its commit exists, it becomes `done`.
3. Claude continues with the first task still at `todo`.

At most the task that was in progress is lost.

## Optional: multi-agent loop

`docs/roadmap/quince-roadmap-loop.workflow.js` runs the same steps with subagents and a review per task. It uses many more tokens, so run it only on explicit request:

    Workflow({scriptPath: "/home/sonny/Working_2/Quince/docs/roadmap/quince-roadmap-loop.workflow.js", args: {"today": "<YYYY-MM-DD>"}})
