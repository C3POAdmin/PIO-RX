
---

# 📄 `HOWITWORKS.md`

```markdown
# How It Works — Edge-Based UART Decoding

This document explains the internal mechanics of the system.

---

## 🧠 Core idea

Traditional UART:

> Sample at fixed times → hope signal matches

This system:

> Measure real signal timing → reconstruct data

---

## 🔍 Step 1 — Edge detection (PIO)

The PIO state machine:

- monitors a GPIO pin
- detects transitions:
  - HIGH → LOW
  - LOW → HIGH

Each transition is called an **edge**

---

## ⏱ Step 2 — Timing measurement

PIO maintains a counter:

Start counter at max
↓
Decrement every loop
↓
When edge occurs:
push counter value


CPU receives:


delta_time = previous_counter - current_counter


Converted to microseconds:


run_us = delta_counts × loop_time


---

## 📊 Step 3 — Convert edges → runs

Each edge defines a **run**:


[ HIGH for 104 µs ]
[ LOW for 104 µs ]
[ HIGH for 208 µs ]
...


So we now have:

- level (HIGH / LOW)
- duration (µs)

---

## 🔢 Step 4 — Convert runs → bits

UART bit time:


9600 baud → ~104.17 µs per bit


We estimate:


nbits = round(run_us / bit_us)


Example:


run = 208 µs HIGH → ≈ 2 bits of '1'
run = 104 µs LOW → ≈ 1 bit of '0'


---

## 🧩 Step 5 — Reconstruct UART frame

UART format:


Idle = HIGH

Start bit = LOW
Data bits = LSB first
Stop bit = HIGH


State machine:


WAIT_START → DATA → STOP → DONE


---

## 🔄 Step 6 — Adaptive timing

Each run gives a timing estimate:


observed_bit_us = run_us / nbits


We adjust slowly:


bit_us = 0.98 × old + 0.02 × observed


This tracks:

- baud drift
- oscillator variation
- temperature effects

---

## ⚠️ Step 7 — Handling real-world issues

### 1. Noise / false edges

Reject small runs:


if run_us < 0.35 × bit_us → ignore


---

### 2. Long runs (no edges)

UART allows:


11111111
00000000


No edges occur.

Solution:

- estimate number of bits from duration
- optionally use idle flush

---

### 3. Stop bit validation

If stop bit is not HIGH:

- treat as framing error
- resync immediately

---

## 🧠 Why this works better

### Traditional UART failure


Device baud drifts →
sampling point shifts →
last bits sampled near edge →
corruption


---

### This system


Measure actual timing →
adjust per run →
no accumulation of error


---

## 📉 Timing comparison

| Method | Accuracy |
|-------|--------|
| CPU timestamps | µs jitter |
| PIO timing | cycle-accurate (ns scale) |

---

## 🧠 Key insight

You don’t need:

- perfect sampling
- fixed timing

You only need:

> **correct average timing per run**

---

## 🔄 Conceptual model

This behaves like:

- a **software UART**
- with a **loose PLL (phase tracking)**
- driven by **real signal edges**

---

## 💥 Result

- Stable decoding from unstable sources
- No manual baud tweaking
- Works where hardware UART fails

---

## 🧾 TLDR

- PIO measures **when things happen**
- CPU decides **what it means**

👉 Timing first, interpretation second.

