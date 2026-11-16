# Security design

## Threats considered

| Threat | Mitigation | Verified by |
|---|---|---|
| A process reports checkpoints for someone else's task to hide a failure | Reports accepted only from the registering connection (kernel `scoid`) | Scenario stage S: 10 forged pulses rejected |
| An unauthorised process registers to disturb supervision | Custom permission `latewatch:register`, granted only to `demo_plant_t`; check fails closed | Stage R: EPERM, logged, counted |
| A compromised supervisor is used to attach paths or change types | `secpol_transition_type` to `latewatchd_run_t`: no `pathspace`, `settypeid` only to `demo_plant_t` | Policy review; status shows the run type |
| The diagnostic path stalls supervision | `TimerTimeout` on send and reply to the recorder (20 ms); recorder replies before working | Design; recorder start-up failure did not affect supervision checks |
| The recorder's analysis competes with real-time work | Explicit drop to priority 10 after the inherited-priority receive | Design |
| Repository leaks QNX material or secrets | Source only; `.gitignore` excludes images, keys, `.qnx/` | Release audit |

## Policy workflow

1. Build an image with `mkqnximage --secpol=develop`; `secpolgenerate` runs and
   records what every process does.
2. Run `tests/system/scenario.sh` with the daemons started under their types.
3. Fetch `/dev/secpolgenerate/policy` and run `tools/curate_policy.py`.
4. Review, compile with `secpolcompile`, rebuild with `--secpol=secure --policy=...`.
5. Run the scenario with `EXPECT_REGISTER=deny`.

The `lw_blackbox_t` rules were written by hand (pathspace, public_channel,
trace, xprocess_query) after the generator did not re-emit them, and were then
verified in secure mode.

## Not covered

- Denial-of-service by a process that is allowed to connect (for example
  flooding pulses). Channel connection is restricted by the policy, but
  latewatchd does not rate-limit a permitted client.
- The status file is world readable without a policy (0444); with the policy
  the `mount_point` rule restricts it to owner and group.
- No claim of compliance with any safety or security standard.
