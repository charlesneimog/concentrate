# Behavioral state timing

Concentrate models estimated behavioral states from continuously observed
activity. The activity classifier and state estimator run independently of
the model. A state may continue across application changes, focus log intervals,
and database checkpoints.

## Embedded chain and duration observations

The embedded chain estimates the next **distinct** state. Each row assigns
Laplace mass only to its six admissible destinations. For a source state
\(i\), destination \(j\), discounted count \(w_{ij}\), and smoothing \(\alpha\),
\(p_{ij} = (w_{ij} + \alpha) / (\sum_{k \ne i} w_{ik} + 6\alpha)\).
Self-transitions have zero probability in this matrix. Unknown activity
ends the sequence. A row with sparse evidence displays its smoothed
distribution and withholds a recommended destination.

The estimator confirms a candidate after eight seconds of consistent
observation. It uses the candidate's first observation as the estimated
state boundary. Durations use a steady clock. Calendar timestamps and the
project, category, time of day, weekday, and Pomodoro context are saved for
historical analysis. Context is taken at the first observation of the
state. A new observation session starts measuring the first state it
observes.

A pause, privacy pause, lock, suspend, shutdown, IPC interruption, missing
window, or uncertain observation can end an observed state. An interrupted
confirmed state contributes one right-censored duration, with the last
supported observation as its lower bound. A tentative change can shorten
that lower bound to the candidate's onset. The interrupted interval
adds no transition count. A crash may leave a state without a finishing
record.

## Survival and temporal forecasts

Each global or contextual histogram stores completed exits by destination
and right-censored observations by duration bin. At a bin with \(r\)
observations at risk and \(d\) observed exits, the grouped Kaplan–Meier
survival estimate multiplies the preceding survival by \(1-d/r\).
Censored observations leave the risk set after exits in their bin. The
estimator assigns each destination its share of that bin's exit mass,
using \(S_{\mathrm{before}}d_j/r\). This is a grouped version of the
competing-risk cumulative incidence calculation. Estimates assume that
interruption is independent of the eventual outcome given the modeled
context. Privacy pauses and locks can violate that assumption.
[Competing-risks survival analysis](https://www.bmj.com/content/378/bmj-2022-071349.long)

When an edge has enough completed samples, its cumulative incidence
estimates the conditional duration shape. The estimate preserves the
parent curve's unresolved tail and shares that tail in the proportions
identified by observed exits. A weighted blend with the parent state's
curve regularizes the edge shape. Duration selection uses the first
supported option in this order.

1. Contextual duration for this transition.
2. Contextual duration for this state.
3. Global duration for this transition.
4. Global duration for this state.

The context model considers project, task category, Pomodoro, six-hour
time block, and weekday in that order. Sparse or unsupported contextual
curves fall back to eligible broader curves. Transition and duration
statistics use the same configurable exponential half-life. Both models
cap the number of contextual keys at 96. Effective sample counts discount
old observations. The dashboard shows transition support, duration
support, the effective risk set at the current age, and state evidence
separately. Support scores are heuristic.

Let \(F_{ij}(t)\) be the selected conditional duration distribution. The
joint first-exit kernel is \(Q_{ij}(t)=p_{ij}F_{ij}(t)\). Its total survival
is \(S_i(t)=1-\sum_j Q_{ij}(t)\). At age \(t\), the exit estimate over a
further \(h\) seconds is \(1-S_i(t+h)/S_i(t)\). The probability of going
directly to \(j\) within that horizon is
\((Q_{ij}(t+h)-Q_{ij}(t))/S_i(t)\).
The next destination given the elapsed time uses
\((p_{ij}-Q_{ij}(t))/S_i(t)\).

The histogram interpolates within bins. It preserves an open tail
above the largest configured bin. When the survival denominator is zero
or the elapsed time or horizon lacks follow-up, the conditional estimate
is unavailable. The remaining median is the time needed for conditional
survival to fall to one half. The dashboard also reports percentiles,
completed-only moments, and the modeled median for a direct return to
focused work when that edge has enough observations.

The optional future occupancy view sums paths through multiple
transitions using a 30-second renewal grid and the same current context
throughout the scenario. Unresolved probability mass represents paths
that run beyond available follow-up or enter states with too little data.
The transition-count forecast in the embedded-chain panel uses jump
counts. The timed view and the occupancy view use clock horizons.

## Settings and storage

**Behavior settings** exposes duration bins in seconds, time horizons
in minutes, and minimum completed sample counts for state, contextual,
and transition-specific estimates. The defaults use finite bounds from
15 seconds to 180 minutes, plus an overflow bin, and forecast at 1, 5,
10, 15, 30, and 60 minutes. The model's half-life and context toggles apply
to both transition and duration learning.

The SQLite migration adds duration events and histogram counts alongside
existing activity, Markov counts, settings, and intervention feedback.
The historical backfill merges contiguous same-state intervals and inserts
a completed duration when consecutive confirmation records bracket the
merged interval. It leaves ambiguous intervals without a reconstructed
duration. New events and their count updates are committed together.
Retraining streams the retained events through the same increment and
decay rules. Reset clears both model estimates and starts a fresh
observation sequence. Retention and learned-data deletion apply to the
duration tables. The original focus and monitoring logs are independent
of these controls.

Live learning processes state endings, and the scheduler reuses compiled
curves for its normal status samples. Multi-transition occupancy is
computed on demand when its dashboard section is open. The app keeps
modeling and predictions local.
