* SPDX-License-Identifier: Apache-2.0
* SPDX-FileCopyrightText: 2026 Compact 64 contributors
* The SID's audio output stage on the "SID and internal audio output" sheet,
* as drawn: R1701, R1702, C1709, Q1701, R1703, C1712, C1714 and, on the AV
* sheet, R502 at the white RCA jack. FB1703 is left out (a few ohm at audio
* frequencies).
*
* The SID (U1701 pin 27) is a source follower; it is modelled as a voltage
* source through 200 ohm, which with R1701 gives about 4.5 V DC at the pin
* at VDD = 9 V (sources give 4.75 V for the 8580) and follows VDD. The
* signal "sig" is scaled to the pin by the same divider: 3 Vpp at "sig"
* is 2.5 Vpp at the pin, about the SID's maximum.
*
*   vdd9  +9V
*   sid   U1701 pin 27 (AUDIO)
*   emit  Q1701 emitter
*   aout  AUDIO_OUT (white RCA jack, behind C1714)
.subckt sidstage vdd9 sid emit aout
R1701 sid 0 1k
R1702 sid b 10k
C1709 b 0 1n
Q1701 vdd9 b emit MMBT3904
R1703 emit 0 1k
C1712 emit 0 220p
C1714 emit aout 22u
R502 aout 0 100k
.ends

* Generic 2N3904/MMBT3904 Gummel-Poon model.
.model MMBT3904 NPN(IS=6.734f XTI=3 EG=1.11 VAF=74.03 BF=416.4 NE=1.259
+ ISE=6.734f IKF=66.78m XTB=1.5 BR=.7371 NC=2 ISC=0 IKR=0 RC=1 CJC=3.638p
+ MJC=.3085 VJC=.75 FC=.5 CJE=4.493p MJE=.2593 VJE=.75 TR=239.5n TF=301.2p
+ ITF=.4 VTF=4 XTF=2 RB=10)

* The SID: DC level from VDD, plus the signal from node "sig".
.subckt sid vdd9 sig out
Bsid s 0 V = 0.6*V(vdd9) + V(sig)*min(1, V(vdd9)/8)
Rsid s out 200
.ends
