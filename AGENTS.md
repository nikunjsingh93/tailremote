# AI Development Instructions

This project is developed using multiple AI coding agents, including Codex, Claude Code, OpenCode, and Pi Agent.
They share what they know through these files:

| File | Purpose | Updated |
| --- | --- | --- |
| `AGENTS.md` | How to work here | Rarely |
| `.ai/PROJECT.md` | Architecture, decisions, pitfalls | When something important changes |
| `.ai/HANDOFF.md` | Current state and next steps | At the end of each session |

`SKILL.md` is something else: it tells an agent how to install and run TailRemote, not how to develop it.

## Starting a session

1. Read `.ai/PROJECT.md` for project architecture and historical decisions.
2. Read `.ai/HANDOFF.md` for recent work, open issues, and next steps.
3. Inspect relevant source files and `git status` to verify that the documented state is still accurate.
4. Continue from the latest confirmed project state instead of restarting work.

## During development

- Follow existing patterns and architecture. Prefer modifying existing code over unnecessary rewrites.
- Preserve unrelated user changes.
- Record important technical decisions, discoveries, and failed approaches in `.ai/PROJECT.md`.
- Treat actual source code and tests as the source of truth if documentation is outdated.

## Rules for this repository

- This is a modified copy (fork) of LewisOrton/tailremote. Work goes to the fork's `x11-host` branch.
  Do not open pull requests upstream: they are closed automatically.
- **The repository is public.** Never commit passwords, access codes, API keys, email addresses, machine names,
  IP addresses or local paths, in these files either. Look through the staged diff for them before each commit.
- Before committing, check that `git config user.email` is the owner's GitHub no-reply address.
- Do not weaken the access code, or suggest forwarding port 7444 to the internet.
- `linux/src/host`, `web/` and `tailrtc/` are shared by several platforms. After changing them, check the others.
- A new text in the web page needs a key in `web/i18n.js` and in every file in `web/i18n/`. A test checks this.
- Computers and phones that run a host are in daily use. Ask before deploying to one, and do not restart a host
  while someone is connected. Use a throwaway access code for tests.
- Ask before publishing a release, changing system settings, or anything that needs `sudo`.

## Ending a session

After completing a substantial task, or when asked to hand off, update `.ai/HANDOFF.md`:

- What was completed and what remains unfinished
- Important files changed
- Known bugs or blockers
- Commands run and their results
- The specific next step another agent should take

Keep handoff notes concise, accurate, and useful. Do not claim work was tested unless the tests actually ran.
Never overwrite important previous findings without checking whether they are still relevant.
