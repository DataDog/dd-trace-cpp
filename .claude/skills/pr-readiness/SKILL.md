---
name: pr-readiness
description: >-
  Assess if a pull request is ready for human review.
  Use when given a PR URL, before requesting or starting a review.
argument-hint: <pr-url>
allowed-tools: Read Grep Glob Bash(gh pr view:*) Bash(gh pr diff:*) Bash(gh pr checks:*) Bash(gh api:*)
---

# PR Readiness

Assess if the PR at `$ARGUMENTS` is ready for human review.
Report what does not comply with the contribution guidelines of the PR's target repository.
Do not edit files. Do not post on GitHub.
Works for any repository, whatever the current checkout.

## 1. Collect the PR Data

TODO

## 2. Read the Contribution Guidelines of the Target Repository

TODO

## 3. Check the PR

TODO

## 4. Report

TODO
