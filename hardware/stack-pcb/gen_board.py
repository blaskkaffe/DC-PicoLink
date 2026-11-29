#!/usr/bin/env python3
"""Generate the DC-PicoLink stack PCB (KiCad 7, pcbnew Python API).

The board is the middle layer of a 3-board stack: RP2040-Zero on the top face (face up), ESP32-S3
SuperMini on the bottom face (face down), both USB ports at the board's square end. The other end
is a full-size SD card that goes into the slot of the DC SD adapter on the Dreamcast's serial port;
a 7-hole row behind it takes a ribbon cable instead, for anyone who cuts the card end off.
The slot card's push-push microSD socket sits between the card end and the stack.

Run:  python3 gen_board.py out.kicad_pcb       (then route: see make.sh)
Coordinates in mm, KiCad's y axis points down. Viewed from the top (the Zero's face = the card's
label side): the SD contact edge is at the top (y = 0), the USB end at the bottom.
"""
import sys
import pcbnew

FP = "/usr/share/kicad/footprints"
OUT = sys.argv[1] if len(sys.argv) > 1 else "dc-picolink-stack.kicad_pcb"

P = 2.54
WC = 24.0           # SD card width (card end)
WB = 18.0           # body width = the modules' width
XB0, XB1 = (WC - WB) / 2, (WC + WB) / 2     # body edges, 3 .. 21
XL, XR = WC / 2 - 3 * P, WC / 2 + 3 * P     # the two pin columns, 15.24 mm apart (4.38 / 19.62)
CARD = 22.0         # card end: how deep the adapter takes a card (32 mm card - ~12 mm sticking out) + 2 mm
YH = CARD + 2.0     # ribbon-cable row
YW = YH + P         # W5500 row, under the ribbon row
YS0, YS1 = YW + 1.9, YW + 1.9 + 17.4        # microSD socket zone
Y9 = YS1 + 1.9      # the Zero's bottom row (GP8 .. GP14) = position 9 of the side columns
L = Y9 + 8 * P + 1.3                        # USB end: 1.3 mm past position 1
X = lambda k: XL + k * P            # column k of the rows (0 .. 6)
G = lambda k: XL + (k + 0.5) * P    # the gap right of column k


def ypos(n):        # side position n: 1 at the USB end, 9 = the bottom row's corners
    return Y9 + P * (9 - n)


def mm(v):
    return pcbnew.FromMM(v)


def pt(x, y):
    return pcbnew.VECTOR2I(mm(x), mm(y))


board = pcbnew.BOARD()
ds = board.GetDesignSettings()
ds.SetBoardThickness(mm(1.6))
ds.m_TrackMinWidth = mm(0.2)
ds.m_MinClearance = mm(0.15)          # the socket maker's own land pattern has 0.15 mm in one spot
ds.m_ViasMinSize = mm(0.6)
ds.m_MinThroughDrill = mm(0.3)
ds.m_HoleToHoleMin = mm(0.25)
ds.m_CopperEdgeClearance = mm(0.3)
ds.m_MinSilkTextHeight = mm(0.6)      # small labels: 18 mm is narrow (fabs print 0.6 mm, a little soft)
dflt = ds.m_NetSettings.m_DefaultNetClass
dflt.SetTrackWidth(mm(0.25)); dflt.SetClearance(mm(0.2)); dflt.SetViaDiameter(mm(0.7)); dflt.SetViaDrill(mm(0.35))

nets = {}


def net(name):
    if name not in nets:
        n = pcbnew.NETINFO_ITEM(board, name)
        board.Add(n)
        nets[name] = n
    return nets[name]


def add_text(s, x, y, size=0.8, layer=pcbnew.F_SilkS, rot=0, bold=False, mirror=False):
    t = pcbnew.PCB_TEXT(board)
    t.SetText(s)
    t.SetPosition(pt(x, y))
    t.SetLayer(layer)
    t.SetTextSize(pcbnew.VECTOR2I(mm(size), mm(size)))
    t.SetTextThickness(mm(size * (0.2 if bold else 0.15)))
    if rot:
        t.SetTextAngle(pcbnew.EDA_ANGLE(rot, pcbnew.DEGREES_T))
    if mirror:
        t.SetMirrored(True)
    board.Add(t)


def add_line(x1, y1, x2, y2, layer=pcbnew.Edge_Cuts, w=0.1):
    s = pcbnew.PCB_SHAPE(board)
    s.SetShape(pcbnew.SHAPE_T_SEGMENT)
    s.SetStart(pt(x1, y1)); s.SetEnd(pt(x2, y2))
    s.SetLayer(layer); s.SetWidth(mm(w))
    board.Add(s)


def track(points, netname, width=0.3, layer=pcbnew.F_Cu):
    for (a, b) in zip(points, points[1:]):
        t = pcbnew.PCB_TRACK(board)
        t.SetStart(pt(*a)); t.SetEnd(pt(*b)); t.SetWidth(mm(width)); t.SetLayer(layer)
        t.SetNet(net(netname)); t.SetLocked(True); board.Add(t)


def via(x, y, netname):
    v = pcbnew.PCB_VIA(board)
    v.SetPosition(pt(x, y)); v.SetWidth(mm(0.8)); v.SetDrill(mm(0.4))
    v.SetLayerPair(pcbnew.F_Cu, pcbnew.B_Cu); v.SetNet(net(netname)); v.SetLocked(True); board.Add(v)


# ---- outline: the SD card end (corner chamfer on the pin-9 side: top right seen from the label side),
# then the body at the modules' width
CH = 4.0
outline = [(0, 0), (WC - CH, 0), (WC, CH), (WC, CARD), (XB1, CARD), (XB1, L), (XB0, L), (XB0, CARD),
           (0, CARD), (0, 0)]
for (a, b) in zip(outline, outline[1:]):
    add_line(a[0], a[1], b[0], b[1])


# ---- footprints -------------------------------------------------------------------------------
def load(lib, name, ref, x, y, rot=0, value=None, back=False):
    fp = pcbnew.FootprintLoad(f"{FP}/{lib}.pretty", name)
    fp.SetFPID(pcbnew.LIB_ID(lib, name))
    fp.SetReference(ref)
    if value:
        fp.SetValue(value)
    fp.SetPosition(pt(x, y))
    if rot:
        fp.SetOrientationDegrees(rot)
    fp.Value().SetVisible(False)
    fp.Reference().SetLayer(pcbnew.F_Fab)
    board.Add(fp)
    if back:
        fp.Flip(fp.GetPosition(), False)
    return fp


def setnets(fp, m):
    for pad in fp.Pads():
        n = m.get(pad.GetNumber())
        if n:
            pad.SetNet(net(n))


def new_fp(ref, value, x, y):
    fp = pcbnew.FOOTPRINT(board)
    fp.SetReference(ref); fp.SetValue(value)
    fp.SetPosition(pt(x, y))
    fp.Reference().SetVisible(False); fp.Value().SetVisible(False)
    board.Add(fp)
    return fp


def place_pad(fp, p, x, y):
    fp.Add(p)
    o = fp.GetPosition()
    p.SetPos0(pcbnew.VECTOR2I(mm(x) - o.x, mm(y) - o.y)); p.SetPosition(pt(x, y))


def tht_pad(fp, num, x, y, netname, drill=1.0, size=1.7, square=False, oval=None):
    p = pcbnew.PAD(fp)
    p.SetNumber(num)
    p.SetAttribute(pcbnew.PAD_ATTRIB_PTH)
    if oval:                                         # (w, h): narrow pads where two tracks pass between
        p.SetShape(pcbnew.PAD_SHAPE_OVAL)
        p.SetSize(pcbnew.VECTOR2I(mm(oval[0]), mm(oval[1])))
    else:
        p.SetShape(pcbnew.PAD_SHAPE_RECT if square else pcbnew.PAD_SHAPE_CIRCLE)
        p.SetSize(pcbnew.VECTOR2I(mm(size), mm(size)))
    p.SetDrillSize(pcbnew.VECTOR2I(mm(drill), mm(drill)))
    p.SetLayerSet(pcbnew.PAD.PTHMask())
    place_pad(fp, p, x, y)
    if netname:
        p.SetNet(net(netname))
    return p


def smd_pad(fp, num, x, y, w, h, netname, back):
    p = pcbnew.PAD(fp)
    p.SetNumber(num)
    p.SetAttribute(pcbnew.PAD_ATTRIB_SMD)
    p.SetShape(pcbnew.PAD_SHAPE_RECT)
    p.SetSize(pcbnew.VECTOR2I(mm(w), mm(h)))
    ls = pcbnew.LSET()
    for l in ((pcbnew.B_Cu, pcbnew.B_Mask, pcbnew.B_Paste) if back else (pcbnew.F_Cu, pcbnew.F_Mask, pcbnew.F_Paste)):
        ls.AddLayer(l)
    p.SetLayerSet(ls)
    place_pad(fp, p, x, y)
    if netname:
        p.SetNet(net(netname))
    return p


def npth(fp, x, y, d):
    p = pcbnew.PAD(fp)
    p.SetNumber("")
    p.SetAttribute(pcbnew.PAD_ATTRIB_NPTH)
    p.SetShape(pcbnew.PAD_SHAPE_CIRCLE)
    p.SetSize(pcbnew.VECTOR2I(mm(d), mm(d)))
    p.SetDrillSize(pcbnew.VECTOR2I(mm(d), mm(d)))
    p.SetLayerSet(pcbnew.PAD.UnplatedHoleMask())
    place_pad(fp, p, x, y)


# ---- the stack holes. Seen from the top, USB at the bottom: the Zero's 5V..GP15 side is on the right,
# GP0..GP7 on the left, and its bottom edge (GP8 GP9 GP10 GP11 GP12 GP13 GP14, left to right in this
# view) is one row whose two ends are the side columns' position 9.
ZR = ["+5V", "GND", "+3V3", "GP29", "GP28", "W_MOSI", "GP26", "GP15", "GP14"]
ZL = ["W_CS", "W_MISO", "W_SCLK", "GP3_HS", "GP4_MISO", "GP5_CS", "GP6_SCK", "GP7_MOSI", "GP8_DR"]
# The W5500 runs on four ESP32 pins that reach this board where the Zero has nothing: IO43 (CS),
# IO44 (MISO), IO1 (SCLK) under the Zero's unused GP0-GP2, IO11 (MOSI) under its unused GP27.
TOP_LABEL = {"W_CS": "CS", "W_MISO": "MISO", "W_SCLK": "SCK", "W_MOSI": "MOSI"}
BOT = ["GP9", "GP10", "GP11", "GP12", "GP13"]                 # x = XL + 1..5 pitches
# F = one long pin through all three boards, Z = Zero to this board only (cut flush underneath),
# E = ESP32 to this board only (cut flush on top; no Zero pin). The bottom row GP9-GP13 is all Z.
FIT_R = ["F", "F", "Z", "Z", "Z", "E", "Z", "Z", "Z"]
FIT_L = ["E", "E", "E", "F", "F", "F", "F", "F", "F"]
ESP_R = ["5V", "GND", "3V3", "IO13", "IO12", "IO11", "IO10", "IO9", "IO8"]
ESP_L = ["IO43", "IO44", "IO1", "IO2", "IO3", "IO4", "IO5", "IO6", "IO7"]

stack = new_fp("J1", "Stack: RP2040-Zero above, ESP32-S3 SuperMini below", WC / 2, Y9 + 10)
ROW = (1.4, 1.9)    # the bottom row: narrow oval pads, two tracks fit in each gap
for i in range(9):
    n = i + 1
    tht_pad(stack, f"R{n}", XR, ypos(n), ZR[i], square=(n == 1), oval=ROW if n == 9 else None)
    tht_pad(stack, f"L{n}", XL, ypos(n), ZL[i], oval=ROW if n == 9 else None)   # link pins: no tracks
for k, n in enumerate(BOT):
    tht_pad(stack, n, XL + (k + 1) * P, Y9, n, oval=ROW)

# ---- SD card contacts: bottom copper (the card's contact face), no paste. Contact centres from the
# card's centre line as in KiCad's SD socket footprints (TE 2041021, Kyocera 145638). SD contacts 8 and
# 9 (DAT1/DAT2) are not wired in the adapter and get no pad.
SDX = {"1": 6.875, "2": 4.375, "3": 1.875, "4": -0.625, "5": -3.125, "6": -5.625, "7": -8.055}
SDN = {"1": "GP12", "2": "GP10", "3": "GND", "4": "DC_3V3", "5": "GP9", "6": "GND", "7": "GP11"}
# The contacts run right out to the card's edge, like a real card's fingers, with rounded corners.
CONT_Y1 = 6.4                                    # the contacts' inner end
edge = new_fp("J2", "SD card edge to the DC SD adapter", WC / 2, 3.2)
for num, dx in SDX.items():
    p = pcbnew.PAD(edge)
    p.SetNumber(num)
    p.SetAttribute(pcbnew.PAD_ATTRIB_SMD)
    p.SetShape(pcbnew.PAD_SHAPE_ROUNDRECT)
    p.SetRoundRectRadiusRatio(0.25)
    p.SetSize(pcbnew.VECTOR2I(mm(1.6), mm(CONT_Y1)))
    ls = pcbnew.LSET(); ls.AddLayer(pcbnew.B_Cu); ls.AddLayer(pcbnew.B_Mask)
    p.SetLayerSet(ls)
    place_pad(edge, p, WC / 2 + dx, CONT_Y1 / 2)
    p.SetNet(net(SDN[num]))

# ---- ribbon-cable row right behind the card end: the same signals in the contacts' order, so the card
# end is wired straight into it (fixed tracks) and can be cut off.
# power in the middle, ground between 3.3 V and 5 V
RIB = [("GP11", "RXD", "4"), ("GP9", "CTS", "7"), ("DC_3V3", "3V3", "10"), ("GND", "GND", "3"),
       ("VIN", "5V", "1"), ("GP10", "TXD", "5"), ("GP12", "RTS", "6")]
rib = new_fp("J5", "Dreamcast serial: ribbon cable / 5 V in", WC / 2, YH)
for k, (n, lab, dcpin) in enumerate(RIB):
    tht_pad(rib, str(k + 1), XL + k * P, YH, n, oval=ROW)
# W5500 row: wire a module with six jumper wires (the common blue module has its own 3.3 V regulator
# and is fed from 5 V; its RST, INT and 3V3 pins stay unconnected: the firmware polls)
WROW = [("W_SCLK", "SCK"), ("W_MISO", "MISO"), ("W_CS", "CS"), ("GND", "GND"), ("+3V3", "3V3"), ("W_MOSI", "MOSI")]
wrow = new_fp("J6", "W5500 module (jumper wires)", WC / 2, YW)
for k, (n, lab) in enumerate(WROW):
    tht_pad(wrow, str(k + 1), XL + k * P, YW, n, oval=ROW)
# ---- microSD socket: TF-01A push-push (Korean Hroparts, LCSC C91145, about 0.10-0.20 USD), on the
# bottom face, its opening at the left edge (its pins face the Zero's GP14-GP29 side). Land pattern as in Bus Pirate 5's TF-01A_C91145. Pins 1-8
# are the microSD contacts (DAT2, CS, CMD, VDD, CLK, VSS, DAT0, DAT1), 9 the card switch (not used),
# 11 the shell.
TF_PADS = [(str(i + 1), 2.185 - 1.1 * i, -14.85, 0.7, 1.3) for i in range(9)] + [
    ("11", -7.715, -14.0, 1.2, 1.4), ("11", 6.965, -14.0, 1.2, 1.4),
    ("11", -7.76, -4.3, 1.2, 2.0), ("11", 7.76, -4.3, 1.2, 2.0)]
TF_HOLES = [(-4.95, -4.01), (3.05, -4.01)]
TF_CY = -9.575                                   # midway between the contact row and the front pads
TF_NETS = {"2": "GP14", "3": "GP15", "4": "+3V3", "5": "GP26", "6": "GND", "7": "GP28"}   # DAT1/2: SPI leaves them free
SX = XB0 + 0.4 + (-4.3 - TF_CY + 1.0)            # front pads' outer edge 0.4 mm inside the left edge
SY = (YS0 + YS1) / 2


def tf_xy(lx, ly):
    # The part's own top view (looking at it, as mounted, from below the board) has its opening at +y.
    # Seen from the top through the board, that view is mirrored; turned so the opening points to -x.
    return SX - (ly - TF_CY), SY - lx


sd = new_fp("J4", "TF-01A microSD (LCSC C91145)", SX, SY)
for (num, lx, ly, w, h) in TF_PADS:
    x, y = tf_xy(lx, ly)
    n = TF_NETS.get(num)
    if num == "11":
        n = None                                     # the shell legs only hold the socket
    smd_pad(sd, num, x, y, h, w, n, back=True).SetLocalClearance(mm(0.15))  # maker's pattern
for (lx, ly) in TF_HOLES:
    npth(sd, *tf_xy(lx, ly), 1.0)
# the socket's far edge only (its near edge would run into the W5500 names; its back is the pin row)
add_line(XB0 + 0.2, SY + 8.7, 13.2, SY + 8.7, pcbnew.B_SilkS, 0.12)

# ---- the small parts. Each one also lets a track pass under it, like a jumper on an old hand-taped board.
R0805 = ("Resistor_SMD", "R_0805_2012Metric_Pad1.20x1.40mm_HandSolder")
C0805 = ("Capacitor_SMD", "C_0805_2012Metric_Pad1.18x1.45mm_HandSolder")


def by_pos(fp, nets, axis):
    """Nets for a two-pad part by position: nets[0] for the pad with the smaller x (axis 0) or y (axis 1)."""
    pads = sorted(fp.Pads(), key=lambda q: (q.GetPosition().x, q.GetPosition().y)[axis])
    for q, n in zip(pads, nets):
        q.SetNet(net(n))


PIN = {i + 1: SY - (2.185 - 1.1 * i) for i in range(9)}     # y of the socket's contact pins (x = 14.95)
# The parts take SMD (the main choice) or through-hole: each has both, the SMD pads in line with the
# holes and on the same nets. D1, R2 and R1 lie under the ESP32 on the blue face (the plastic spacers
# leave room); C1 and R3 sit right beside the socket's pins, in line with them, so the pins' lines run
# straight out between their pads. R1 is through-hole only: tracks run under its body.
def dual_part(ref, value, holes, size, drill, smd):
    xs = [q[1] for q in holes]; ys = [q[2] for q in holes]
    fp = new_fp(ref, value, sum(xs) / len(xs), sum(ys) / len(ys))
    for (num, x, y, n) in holes:
        tht_pad(fp, num, x, y, n, drill=drill, size=size)   # round: polarity is on the silk
    for (num, x, y, w, h, n) in smd:
        q = smd_pad(fp, num, x, y, w, h, n, True)
        q.SetShape(pcbnew.PAD_SHAPE_ROUNDRECT); q.SetRoundRectRadiusRatio(0.25)
    return fp


# C1 10 uF: 0805, or a radial with 2.0-2.2 mm leads standing. On the card's VDD (pin 4) and VSS (pin 6)
# rows; CLK (pin 5) runs out between its pads.
C1X = 16.8
c1 = dual_part("C1", "10uF", [("1", C1X, PIN[4], "+3V3"), ("2", C1X, PIN[6], "GND")], 1.4, 0.8,
               [("1", C1X, PIN[5] - 1.0, 1.3, 1.0, "+3V3"), ("2", C1X, PIN[5] + 1.0, 1.3, 1.0, "GND")])
# R3 10k: 0805, or standing at 2.54 mm. CS (pin 2) -> VDD keeps the card deselected while the RP2040
# boots; CMD (pin 3) runs out between its pads.
R3X = 18.6
R3T, R3B = PIN[2] - 0.3, PIN[2] - 0.3 + P
r3 = dual_part("R3", "10k", [("1", R3X, R3T, "GP14"), ("2", R3X, R3B, "+3V3")], 1.4, 0.8,
               [("1", R3X, (R3T + R3B) / 2 - 1.0, 1.3, 1.0, "GP14"), ("2", R3X, (R3T + R3B) / 2 + 1.0, 1.3, 1.0, "+3V3")])
# R1 1k: GP13 (the cable's RTS out) -> GP9 (DC CTS / clock sense). Through-hole, right below the
# bottom row: its body spans the tracks that fan out to the pins.
R1Y = Y9 + 2.75
# R2 10k: 0805, or 1/4 W lying flat at 7.62 mm, under the ESP32: the Dreamcast's 3.3 V (down the blue
# face from a via by the W5500 row) -> GP29 (power sense), which leaves on the red face.
R2X, R2T, R2B = 12.0, Y9 + 5.0, Y9 + 5.0 + 3 * P
r2 = dual_part("R2", "10k", [("1", R2X, R2T, "DC_3V3"), ("2", R2X, R2B, "GP29")], 1.6, 0.8,
               [("1", R2X, (R2T + R2B) / 2 - 1.0, 1.3, 1.0, "DC_3V3"), ("2", R2X, (R2T + R2B) / 2 + 1.0, 1.3, 1.0, "GP29")])
# D1: B5819W (SOD-123), or a 1N5819 (DO-41) lying flat at 7.62 mm, under the ESP32 across the USB end:
# 5 V in (anode, left) arrives down the red face; the cathode (band, right) is right beside the 5V pin.
D1A, D1C = (9.3, ypos(1)), (9.3 + 3 * P, ypos(1))
D1M = (D1A[0] + D1C[0]) / 2
d1 = dual_part("D1", "B5819W", [("1", *D1C, "+5V"), ("2", *D1A, "VIN")], 1.8, 1.0,
               [("1", D1M + 1.65, D1A[1], 0.9, 1.2, "+5V"), ("2", D1M - 1.65, D1A[1], 0.9, 1.2, "VIN")])
r1 = new_fp("R1", "1k", XL + P + 5.08, R1Y)
tht_pad(r1, "1", XL + P, R1Y, "GP9", drill=0.8, size=1.4)
tht_pad(r1, "2", XL + 5 * P, R1Y, "GP13", drill=0.8, size=1.4)
for (a_, b_) in (((XL + P + 3.28, R1Y - 0.8), (XL + P + 6.88, R1Y - 0.8)), ((XL + P + 3.28, R1Y + 0.8), (XL + P + 6.88, R1Y + 0.8)),
                 ((XL + P + 3.28, R1Y - 0.8), (XL + P + 3.28, R1Y + 0.8)), ((XL + P + 6.88, R1Y - 0.8), (XL + P + 6.88, R1Y + 0.8))):
    add_line(a_[0], a_[1], b_[0], b_[1], pcbnew.B_Fab, 0.1)

# ---- the three vias the board needs: the second ground contact, the card's supply, the W5500's 5 V
DCV = (9.7, YW + 2.0)     # the Dreamcast's 3.3 V drops to the blue face
VIAS = [(WC / 2 + SDX["6"], 8.4, "GND"), (WC / 2 + SDX["3"], 8.4, "GND"), (13.3, PIN[4], "+3V3"), (*DCV, "DC_3V3")]
for (x, y, n) in VIAS:
    via(x, y, n)


def keepout(x1, y1, x2, y2, layers, tracks=True, vias=True, pour=False):
    z = pcbnew.ZONE(board)
    z.SetIsRuleArea(True)
    z.SetDoNotAllowTracks(tracks); z.SetDoNotAllowVias(vias); z.SetDoNotAllowPads(False)
    z.SetDoNotAllowCopperPour(not pour); z.SetDoNotAllowFootprints(True)
    ls = pcbnew.LSET()
    for l in layers:
        ls.AddLayer(l)
    z.SetLayerSet(ls)
    o = z.Outline(); o.NewOutline()
    for (x, y) in ((x1, y1), (x2, y1), (x2, y2), (x1, y2)):
        o.Append(mm(x), mm(y))
    board.Add(z)


# The card end: on the contact face only the contacts and their stubs, no vias where the slot's springs
# slide.
keepout(0, 0, WC, 5.6, [pcbnew.B_Cu], tracks=True, vias=True)
keepout(0, 0, WC, 7.4, [pcbnew.F_Cu], tracks=False, vias=True, pour=True)


# ---- hand routing --------------------------------------------------------------------------------
# Every track is drawn here, by hand: straight runs joined by true arcs (KiCad arc tracks), in the
# manner of hand-taped boards. Lines that travel together keep a constant pitch and turn on concentric
# arcs, like sand raked around a stone. wire() takes the corner points of a track and rounds each
# corner with the given radius (or a per-corner radius as a third value), shrinking it where the
# straight runs are too short.
import math

F, B = pcbnew.F_Cu, pcbnew.B_Cu


def _arc(a, m, b, netname, width, layer):
    t = pcbnew.PCB_ARC(board)
    t.SetStart(pt(*a)); t.SetMid(pt(*m)); t.SetEnd(pt(*b))
    t.SetWidth(mm(width)); t.SetLayer(layer); t.SetNet(net(netname)); t.SetLocked(True)
    board.Add(t)


def _seg(a, b, netname, width, layer):
    if math.dist(a, b) > 1e-4:
        track([a, b], netname, width, layer)


def wire(netname, layer, width, pts, r=1.5):
    P_ = [(q[0], q[1]) for q in pts]
    R_ = [q[2] if len(q) > 2 else r for q in pts]
    cur = P_[0]
    for i in range(1, len(P_) - 1):
        a, v, b = cur, P_[i], P_[i + 1]
        u1 = ((v[0] - a[0]) / math.dist(a, v), (v[1] - a[1]) / math.dist(a, v))
        u2 = ((b[0] - v[0]) / math.dist(v, b), (b[1] - v[1]) / math.dist(v, b))
        ang = math.acos(max(-1.0, min(1.0, u1[0] * u2[0] + u1[1] * u2[1])))
        if ang < 1e-3 or R_[i] <= 0:
            _seg(cur, v, netname, width, layer); cur = v
            continue
        last = (i == len(P_) - 2)
        tt = min(R_[i] * math.tan(ang / 2), math.dist(a, v), math.dist(v, b) * (1.0 if last else 0.5))
        rr = tt / math.tan(ang / 2)
        A = (v[0] - u1[0] * tt, v[1] - u1[1] * tt)
        Bp = (v[0] + u2[0] * tt, v[1] + u2[1] * tt)
        bis = (u2[0] - u1[0], u2[1] - u1[1]); bl = math.hypot(*bis)
        c = (v[0] + bis[0] / bl * rr / math.cos(ang / 2), v[1] + bis[1] / bl * rr / math.cos(ang / 2))
        d = (v[0] - c[0], v[1] - c[1]); dl = math.hypot(*d)
        M = (c[0] + d[0] / dl * rr, c[1] + d[1] / dl * rr)
        _seg(cur, A, netname, width, layer)
        _arc(A, M, Bp, netname, width, layer)
        cur = Bp
    _seg(cur, P_[-1], netname, width, layer)


def offset(pts, d, r=1.5):
    """The same path moved sideways by d (to the left of travel, as seen on the screen, when d > 0):
    the corners move along their bisectors and the radii grow or shrink, so the two lines turn on
    concentric arcs and keep their pitch through every bend."""
    P_ = [(q[0], q[1]) for q in pts]
    R_ = [q[2] if len(q) > 2 else r for q in pts]
    U = [((b[0] - a[0]) / math.dist(a, b), (b[1] - a[1]) / math.dist(a, b)) for a, b in zip(P_, P_[1:])]
    N = [(u[1], -u[0]) for u in U]
    out = [(P_[0][0] + N[0][0] * d, P_[0][1] + N[0][1] * d)]
    for i in range(1, len(P_) - 1):
        n1, n2, u1, u2 = N[i - 1], N[i], U[i - 1], U[i]
        k = 1 + n1[0] * n2[0] + n1[1] * n2[1]
        side = n1[0] * (u2[0] - u1[0]) + n1[1] * (u2[1] - u1[1])
        rr = R_[i] - d * (1 if side > 0 else -1)
        out.append((P_[i][0] + (n1[0] + n2[0]) / k * d, P_[i][1] + (n1[1] + n2[1]) / k * d, max(rr, 0.3)))
    out.append((P_[-1][0] + N[-1][0] * d, P_[-1][1] + N[-1][1] * d))
    return out


SIG, PWR, GNDW = 0.25, 0.5, 0.5
CX = {n: WC / 2 + SDX[n] for n in SDX}
BIG = 40.0                          # "as round as the room allows": the corner radii are clamped


def S(x0, y0, x1, y1, f=0.5):
    """A lateral shift from x0 to x1 between y0 and y1 as one slow S (two arcs, nothing straight)."""
    ym = y0 + (y1 - y0) * f
    return [(x0, y0 + (ym - y0) * 0.0), (x0, ym - abs(y1 - y0) * 0.25, BIG), (x1, ym + abs(y1 - y0) * 0.25, BIG)]


WAVE_Y0, WAVE_L = 29.0, 8.0          # one rhythm for the whole board: crests every 4 mm, in step


def wave(x, y0, y1, amp=0.4, lam=None, phase=1):
    """A vertical run at x between y0 and y1 that sways by +-amp. Every wave on the board shares one
    grid of crests, so neighbouring lines ripple together like sand raked around a stone."""
    pts, k = [], math.ceil((y0 + 1.0 - WAVE_Y0) / (WAVE_L / 2))
    while WAVE_Y0 + k * WAVE_L / 2 < y1 - 1.0:
        pts.append((x + (1 if k % 2 else -1) * amp * phase, WAVE_Y0 + k * WAVE_L / 2, BIG)); k += 1
    return pts


# -- the card end ---------------------------------------------------------------------------------
# Ground: both ground contacts drop through a via to the label face, where a ground pour fills the
# card end and reaches the ribbon's GND hole. The five other lines get the contact face to themselves,
# with the plane right under them. Each eases into its ribbon hole in one smooth bow; the bows differ
# just enough that all five lines have the same length.
def card_strand(x0, x1, bow, y0=6.0, y1=YH, ya=8.6, yb=21.8, step=0.5):
    pts = [(x0, y0)]
    nseg = int((yb - ya) / step)
    for i in range(nseg + 1):
        t = i / nseg
        e = t * t * t * (t * (6 * t - 15) + 10)           # smootherstep: no kink where it starts or ends
        pts.append((x0 + (x1 - x0) * e - bow * math.sin(math.pi * t), ya + (yb - ya) * t))
    pts.append((x1, y1))
    return pts


def plen(pts):
    return sum(math.dist(a[:2], b[:2]) for a, b in zip(pts, pts[1:]))


CARD_MAP = (("7", 0), ("5", 1), ("4", 2), ("2", 5), ("1", 6))
BOW0 = 0.9
target = max(plen(card_strand(CX[n], X(k), BOW0)) for n, k in CARD_MAP)
CARD_PTS = {}
for n, k in CARD_MAP:
    lo, hi = 0.0, 4.0
    for _ in range(40):                                 # the bow that gives the common length
        mid = (lo + hi) / 2
        (lo, hi) = (mid, hi) if plen(card_strand(CX[n], X(k), mid)) < target else (lo, mid)
    CARD_PTS[n] = card_strand(CX[n], X(k), lo)
    print(f"card line {n}: bow {lo:.3f} mm, length {plen(CARD_PTS[n]):.3f} mm")
for (n, _), (m, _) in zip(CARD_MAP, CARD_MAP[1:]):     # neighbours keep their distance
    d = min(math.dist(a, b) for a in CARD_PTS[n][1:-1] for b in CARD_PTS[m][1:-1])
    assert d > 0.6, (n, m, d)
for n, k in CARD_MAP:
    wire(SDN[n], B, SIG, [(q[0], q[1], BIG) for q in CARD_PTS[n]])
for n in ("3", "6"):
    wire("GND", B, GNDW, [(CX[n], 6.0), (CX[n], 8.4)])
# the ground pour on the label face: the whole card end, with a tongue down to the GND hole
gz = pcbnew.ZONE(board)
gz.SetLayer(F); gz.SetNet(net("GND"))
gz.SetLocalClearance(mm(0.3)); gz.SetMinThickness(mm(0.25)); gz.SetAssignedPriority(1)
gz.SetPadConnection(pcbnew.ZONE_CONNECTION_THERMAL)
gz.SetCornerSmoothingType(pcbnew.ZONE_SETTINGS.SMOOTHING_FILLET); gz.SetCornerRadius(mm(1.2))
gz.SetThermalReliefGap(mm(0.3)); gz.SetThermalReliefSpokeWidth(mm(0.5))
o = gz.Outline(); o.NewOutline()
for (x, y) in ((0.3, 0.3), (WC - CH - 0.1, 0.3), (WC - 0.3, CH + 0.1), (WC - 0.3, CARD - 0.3), (X(3) + 1.6, CARD - 0.3),
               (X(3) + 1.6, YH + 0.9), (X(3) - 1.6, YH + 0.9), (X(3) - 1.6, CARD - 0.3), (0.3, CARD - 0.3)):
    o.Append(mm(x), mm(y))
board.Add(gz)

# -- blue face (ESP32 side) -----------------------------------------------------------------------
# Under the socket the lines run straight and well apart; they bend only where they must, in wide arcs.
YC = (YH + YW) / 2                  # the narrow channel between the two rows
D = Y9 - YS1                        # (the socket's end to the bottom row)
# RXD: along the channel, down through the W5500 row, under the socket, into GP11
RXL = 11.0
wire("GP11", B, 0.2, [(X(0), YH), (X(0) + 1.0, YC, 0.6), (G(2), YC, 0.6), (G(2), YW + 1.0, 1.2),
                      (RXL, YW + 2.4, BIG), (RXL, YS1 - 1.0, BIG), (X(3), Y9 - 0.6, BIG), (X(3), Y9)])
# W5500 SCK, MISO, CS: past D1's cathode and R2, then straight under the socket, through the bottom
# row, and each one peels into its pin with nested quarter circles
LANE = {"W_SCLK": 6.0, "W_MISO": X(1) + 0.03, "W_CS": 7.8}
HEAD = {"W_SCLK": [(X(0), YW), (LANE["W_SCLK"], YW + 2.0, 2.0)],
        "W_MISO": [(X(1), YW)],
        "W_CS": [(X(2), YW), (LANE["W_CS"], YW + 2.1, 2.0)]}
WALL = {"W_SCLK": G(0), "W_MISO": G(1) - 0.23, "W_CS": G(1) + 0.23}
BELOW = {"W_SCLK": G(0) + 0.075, "W_MISO": 6.5, "W_CS": 6.96}
PEEL = {"W_SCLK": (ypos(3), 1.0), "W_MISO": (ypos(2), 1.7), "W_CS": (ypos(1), 2.4)}
for nm in LANE:
    dy = 0.35 if nm == "W_CS" else 0.0
    pts = HEAD[nm] + [(LANE[nm], YS1 - 1.4, 4.0), (WALL[nm], Y9 - 1.0, 4.0),
                      (WALL[nm], Y9 + 3.86 + dy, BIG if nm == "W_SCLK" else 1.4)]
    if nm != "W_SCLK":
        pts += [(BELOW[nm], Y9 + 5.66 + dy, 1.4)]
    yp, rp = PEEL[nm]
    pts += [(BELOW[nm], yp, rp), (XL, yp)]
    wire(nm, B, SIG, pts)
# the Dreamcast's 3.3 V: from the via down under the socket, through the bottom row, into R2
wire("DC_3V3", B, 0.3, [DCV, (9.4, DCV[1] + 1.0, 1.0), (9.4, YS1 - 1.4, 4.0), (G(2), Y9 - 1.0, 4.0), (G(2), Y9 + 1.0, 2.0),
                        (R2X, R2T - 1.6, 2.0), (R2X, R2T)])
# ground: ribbon hole -> W5500 ground straight below it -> a spine under the socket -> the card's VSS
# and C1 -> through the bottom row -> the stack's GND pin
GSP = 12.3
wire("GND", B, GNDW, [(X(3), YH), (X(3), YW)])
wire("GND", B, GNDW, [(X(3), YW), (X(3), YW + 1.2, 1.0), (GSP, YW + 2.4, BIG), (GSP, PIN[6], 0.8), (C1X, PIN[6])])
wire("GND", B, GNDW, [(12.85, PIN[6]), (12.85, YS1 - 0.2, 2.0), (G(3), Y9 - 0.9, 2.0), (G(3), Y9, 0), (G(3), ypos(2) - 2.6, 2.6), (XR, ypos(2))])
# 3.3 V: the W5500's 3V3 hole down beside the spine to the card's VDD, the via to the label face,
# C1 and R3
W3 = 13.0
wire("+3V3", B, 0.3, [(X(4), YW), (13.2, YW + 1.8, 1.2), (W3, YW + 3.2, BIG), (W3, PIN[4] - 0.9, 0.8), (13.3, PIN[4])])
wire("+3V3", B, 0.4, [(13.3, PIN[4]), (14.95, PIN[4])])
wire("+3V3", B, 0.4, [(14.95, PIN[4]), (C1X, PIN[4]), (R3X, PIN[2] - 0.3 + P)])
# the socket's signals run straight out between the leads of C1 and R3, then down the edge as one
# bundle that fans out to the bottom row and the stack's pins
EDGE = {"GP28": 18.94, "GP26": 19.4, "GP15": 19.95, "GP14": 20.5}
GP26P = [(EDGE["GP26"], PIN[5] + 0.6), (EDGE["GP26"], PIN[7] + 2.4, 2.5), (G(4) + 0.23, YS1 + 0.3, 2.5), (G(4) + 0.23, Y9 + 0.5)]
GP28P = offset(GP26P, -0.46)        # heading down, -d is toward -x: the inside of the first bend
wire("GP26", B, SIG, [(14.95, PIN[5]), (EDGE["GP26"], PIN[5], 0.6)] + GP26P[1:-1] +
     [(G(4) + 0.23, ypos(7), 0.9), (XR, ypos(7))])
wire("GP28", B, SIG, [(14.95, PIN[7]), (GP28P[0][0], PIN[7], 0.6)] + GP28P[1:-1] +
     [(GP28P[-1][0], ypos(5), 1.6), (XR, ypos(5))])
wire("GP15", B, SIG, [(14.95, PIN[3]), (EDGE["GP15"], PIN[3], 0.6), (EDGE["GP15"], PIN[7] + 3.0, 3.0),
                      (G(5), YS1 - 0.1, 3.0), (G(5), Y9 + 1.06, 1.0), (XR, ypos(8))])
wire("GP14", B, SIG, [(14.95, PIN[2]), (R3X, PIN[2] - 0.3, 0.6), (EDGE["GP14"], PIN[2] - 0.3, 0.6),
                      (EDGE["GP14"], YS1 - 2.0, 3.0), (XR, YS1 + 0.6, 3.0), (XR, Y9)])

# -- red face (Zero side) -------------------------------------------------------------------------
# CTS: through the W5500 row's first gap, down the left edge past the socket's pegs, into GP9;
# GP9 -> R1 -> GP13
wire("GP9", F, SIG, [(X(1), YH), (G(0), YH + 1.3, 1.0), (G(0), YS1 - 1.0, BIG), (X(1), Y9 - 0.4, BIG), (X(1), Y9)])
wire("GP9", F, SIG, [(X(1), Y9), (X(1), R1Y)])
wire("GP13", F, SIG, [(X(5), Y9), (X(5), R1Y)])
# 5 V in: one long diagonal across the socket zone to the bottom row, then down to D1
wire("VIN", F, PWR, [(X(4), YH), (G(3), YH + 1.3, 1.0), (G(3), YW + 0.9, 1.4), (10.6, YW + 6.0, BIG),
                     (G(1), YS1 - 2.0, BIG), (G(1), Y9)])
wire("+5V", F, PWR, [D1C, (XR, ypos(1))])
# the Dreamcast's 3.3 V: through the W5500 row to its via
wire("DC_3V3", F, 0.3, [(X(2), YH), (G(2), YH + 1.3, 1.0), (G(2), YW + 0.9, 1.0), DCV])
# TXD: alongside 5 V, one long sweep into GP10
wire("GP10", F, SIG, [(X(5), YH), (G(4), YH + 1.3, 1.0), (G(4), YW + 1.0, 1.4), (12.4, YW + 6.0, BIG),
                      (X(2), Y9 - 1.4, BIG), (X(2), Y9)])
# the card's 3.3 V from the via to the stack's 3V3
wire("+3V3", F, 0.4, [(13.3, PIN[4]), (13.3, PIN[4] + 1.2, 4.0), (G(2), Y9 - 1.2, 4.0), (G(2), Y9)])
# W5500 MOSI and RTS: down the right, then in before C1 and R3, into the bottom row
wire("W_MOSI", F, SIG, [(X(5), YW), (17.85, YW + 1.6, 1.0), (17.85, YW + 4.5, 2.5), (15.0, PIN[2] - 1.6, BIG),
                        (15.0, PIN[4] + 1.6, BIG), (G(3), Y9 - 1.0, BIG), (G(3), Y9)])
wire("GP12", F, SIG, [(X(6), YH), (X(6), YW + 4.0, BIG), (15.6, PIN[2] - 1.0, BIG), (15.6, PIN[4] + 1.6, BIG),
                      (X(4), Y9 - 0.8, BIG), (X(4), Y9)])
# R2 and D1: their SMD pads joined to their holes on the blue face
wire("DC_3V3", B, 0.3, [(R2X, R2T), (R2X, (R2T + R2B) / 2 - 1.0)])
wire("GP29", B, 0.3, [(R2X, R2B), (R2X, (R2T + R2B) / 2 + 1.0)])
wire("VIN", B, PWR, [D1A, (D1M - 1.65, D1A[1])])
wire("+5V", B, PWR, [D1C, (D1M + 1.65, D1C[1])])
# GP29: from R2 straight across to its pin
wire("GP29", F, SIG, [(R2X, R2B), (XR, ypos(4))])
# under the Zero: 5 V, 3.3 V, GP29 and MOSI leave the bottom row, pass under R1, gather into one calm
# bundle and peel off to the right-hand pins in nested quarter circles
BUN = {"W_MOSI": 13.9, "+3V3": 10.4, "VIN": D1A[0]}
TOPX = {"W_MOSI": G(3), "+3V3": G(2), "VIN": G(1)}
PEELF = {"W_MOSI": (ypos(6), 1.4), "+3V3": (ypos(3), 3.0)}
WID = {"W_MOSI": SIG, "+3V3": 0.4, "VIN": PWR}
for nm in BUN:
    pts = [(TOPX[nm], Y9), (TOPX[nm], Y9 + 3.86, BIG), (BUN[nm], Y9 + (6.26 if nm == "W_MOSI" else 7.86), BIG)]
    if nm == "VIN":
        pts += [D1A]                                    # into D1, which hands 5 V to the pin beside it
    else:
        yp, rp = PEELF[nm]
        pts += [(BUN[nm], yp, rp), (XR, yp)]
    wire(nm, F, WID[nm], pts)

# ---- silkscreen -------------------------------------------------------------------------------------
add_text("DC-PicoLink", 13.4, 12.6, 1.2, bold=True)
add_text("SD adapter end", 13.4, 14.4, 0.8)
add_text("1.6 mm ENIG", 13.4, 15.9, 0.8)
add_text("R1 1k   R2 R3 10k", 13.4, 17.5, 0.6)
add_text("C1 10u   D1 1N5819", 13.4, 18.6, 0.6)
add_text("cut here for a ribbon cable", WC / 2, CARD - 1.2, 0.7)
add_line(0.6, CARD - 0.4, WC - 0.6, CARD - 0.4, pcbnew.F_SilkS, 0.15)
YN1, YN2 = YH - 1.65, YW + 1.6          # names above the ribbon row and below the W5500 row
for k, (n, lab, dcpin) in enumerate(RIB):
    add_text(lab, X(k), YN1, 0.6)
    add_text(dcpin, X(k) + 0.95, YN1 + 0.25, 0.6, layer=pcbnew.B_SilkS, mirror=True)  # beside the teardrop
add_text("ribbon row: Dreamcast serial pin no.", WC / 2, 17.2, 0.6, layer=pcbnew.B_SilkS, mirror=True)
for k, (n, wl) in enumerate(WROW):
    add_text(wl, X(k), YN2, 0.6)
    add_text(wl, X(k), YN2, 0.6, layer=pcbnew.B_SilkS, mirror=True)
add_text("W5500", X(6), YW + 0.3, 0.6, rot=90)
add_text("W5500", X(6), YW + 0.3, 0.6, layer=pcbnew.B_SilkS, mirror=True, rot=90)
# D1 and R2 bodies on the red face; the diode's band at the cathode end
add_line(D1A[0] + 1.6, D1A[1] - 1.05, D1C[0] - 1.6, D1C[1] - 1.05, pcbnew.B_SilkS, 0.12)
add_text("R2", R2X - 1.5, (R2T + R2B) / 2, 0.6, layer=pcbnew.B_SilkS, mirror=True, rot=90)
add_line(D1C[0] - 1.25, D1C[1] - 1.05, D1C[0] - 1.25, D1C[1] - 0.3, pcbnew.B_SilkS, 0.3)   # D1's band: cathode
add_text("D1", (D1A[0] + D1C[0]) / 2 - 0.6, D1A[1] + 0.02, 0.6, layer=pcbnew.B_SilkS, mirror=True)
# C1 and R3 standing on the blue face: their labels and C1's plus
add_text("C1", C1X - 0.05, PIN[6] + 1.25, 0.6, layer=pcbnew.B_SilkS, mirror=True)
add_text("+", C1X - 1.05, PIN[4] - 0.55, 0.6, layer=pcbnew.B_SilkS, mirror=True)
add_text("R3", R3X, PIN[2] - 1.55, 0.6, layer=pcbnew.B_SilkS, mirror=True)
add_text("R1", 12.0, R1Y, 0.6, layer=pcbnew.B_SilkS, mirror=True)
for dy_ in (-0.8, 0.8):                              # R1's body, on the blue face
    add_line(X(1) + 3.28, R1Y + dy_, X(1) + 6.88, R1Y + dy_, pcbnew.B_SilkS, 0.12)
# which way up, beside R2 (it lies along the middle of the stack)
add_text("Zero face up", 14.6, (ypos(7) + ypos(4)) / 2, 0.7, rot=90, bold=True)
add_text("z: cut under   e: ESP32 pin, cut on top", 13.4, 19.7, 0.6)
add_text("USB end", WC / 2, ypos(1) - 1.45, 0.6)
for i in range(8):                                   # position 9 is the bottom row, numbered below
    dx = 4.6 if i == 7 else 2.9                      # row 8: clear of R1's pads
    add_text(TOP_LABEL.get(ZR[i], ZR[i].replace("+", "")), XR - (4.45 if i == 0 else dx), ypos(i + 1), 0.6)
    add_text(TOP_LABEL.get(ZL[i], ZL[i].split("_")[0]), XL + dx, ypos(i + 1), 0.6)
for k, n in enumerate(["GP8"] + BOT + ["GP14"]):
    add_text(n[2:], XL + k * P, Y9 - 1.45, 0.6)
# bottom face (mirrored text)
add_text("ESP32 face down", 14.6, (ypos(7) + ypos(4)) / 2, 0.7, layer=pcbnew.B_SilkS, mirror=True, rot=90, bold=True)
add_text("microSD", SX + 1.2, SY, 0.9, layer=pcbnew.B_SilkS, mirror=True, rot=90)
# an arrow at the edge where the card goes in (the left edge seen from the top, the right edge from below)
ax = XB0 + 1.0
add_line(ax, SY, ax + 3.2, SY, pcbnew.B_SilkS, 0.2)                 # pointing into the socket
add_line(ax + 3.2, SY, ax + 2.2, SY - 1.0, pcbnew.B_SilkS, 0.2)
add_line(ax + 3.2, SY, ax + 2.2, SY + 1.0, pcbnew.B_SilkS, 0.2)
add_text("card", ax + 1.6, SY - 1.6, 0.6, layer=pcbnew.B_SilkS, mirror=True)
add_text("in", ax + 1.6, SY + 1.6, 0.6, layer=pcbnew.B_SilkS, mirror=True)
for i in range(8):
    dx = 4.6 if i == 7 else 3.0
    if i > 0:                                        # position 1 (5V): D1 lies there on this face
        add_text(ESP_R[i], XR - dx, ypos(i + 1), 0.6, layer=pcbnew.B_SilkS, mirror=True)
    add_text(ESP_L[i], XL + dx, ypos(i + 1), 0.6, layer=pcbnew.B_SilkS, mirror=True)
for num, dx in SDX.items():
    add_text(num, WC / 2 + dx + 0.9, 7.2, 0.6, layer=pcbnew.B_SilkS, mirror=True)
# a small mark beside every hole that is not a full pin: z = cut under, x = no pin, o = optional
for fits, x in ((FIT_R, XR), (FIT_L, XL)):
    for i, f in enumerate(fits[:8]):                 # position 9 is marked with the bottom row
        if f in "ZE":
            xm = x - 1.27 if x > WC / 2 else x + 1.27
            for layer, mir in ((pcbnew.F_SilkS, False), (pcbnew.B_SilkS, True)):
                add_text({"Z": "z", "E": "e"}[f], xm, ypos(i + 1), 0.6, layer=layer, mirror=mir)
for k in range(1, 7):                                # GP9-GP14 of the bottom row: all Zero-only
    for layer, mir in ((pcbnew.F_SilkS, False), (pcbnew.B_SilkS, True)):
        add_text("z", XL + k * P - 1.1, Y9 + 1.25, 0.6, layer=layer, mirror=mir)


# ---- soft flares: every track that ends in a pad or a via meets it through a teardrop -------------
def flare_poly(c, u, hw, w, L):
    """Teardrop from the pad centre c along unit vector u: half width hw at the centre, w/2 at L."""
    v = (-u[1], u[0]); side = []
    for i in range(15):
        f = i / 14
        h = w / 2 * 0.97 + (hw - w / 2 * 0.97) * (1 - f) ** 2.4
        side.append((c[0] + u[0] * L * f, c[1] + u[1] * L * f, h))
    return [(x + v[0] * h, y + v[1] * h) for (x, y, h) in side] + \
           [(x - v[0] * h, y - v[1] * h) for (x, y, h) in reversed(side)]


def add_flares():
    targets = []                                         # (layer, netcode, centre, half size, test)
    for pad in board.GetPads():
        if pad.GetNetCode() <= 0:
            continue
        sz = pad.GetSize(); hw = min(sz.x, sz.y) / 2e6
        for layer in (F, B):
            if pad.IsOnLayer(layer):
                targets.append((layer, pad.GetNetCode(), pad, hw))
    vias = [t for t in board.GetTracks() if t.GetClass() == "PCB_VIA"]
    count = 0
    for t in list(board.GetTracks()):
        if t.GetClass() != "PCB_TRACK":
            continue
        w = t.GetWidth() / 1e6
        for a, b in ((t.GetStart(), t.GetEnd()), (t.GetEnd(), t.GetStart())):
            ln = math.dist((a.x, a.y), (b.x, b.y)) / 1e6
            if ln < 0.25:
                continue
            hit = None
            for (layer, nc, pad, hw) in targets:
                if layer == t.GetLayer() and nc == t.GetNetCode() and pad.HitTest(a):
                    c = pad.GetPosition(); hit = ((c.x / 1e6, c.y / 1e6), hw, pad); break
            if hit is None:
                for v in vias:
                    if v.GetNetCode() == t.GetNetCode() and v.GetPosition() == a:
                        hit = ((a.x / 1e6, a.y / 1e6), v.GetWidth() / 2e6, None); break
            if hit is None:
                continue
            (c, hw, pad) = hit
            hw = min(hw * 0.85, 1.0)
            if hw <= w / 2 + 0.05:
                continue
            # from the pad centre toward the track's far end
            ex, ey = b.x / 1e6, b.y / 1e6
            dx, dy = ex - c[0], ey - c[1]; d = math.hypot(dx, dy)
            if d < 1e-3:
                continue
            u = (dx / d, dy / d)
            # walk out from the centre to the pad's edge along the track, start the flare just inside it
            e = 0.0
            while e < 8 and (pad.HitTest(pt(c[0] + u[0] * (e + 0.05), c[1] + u[1] * (e + 0.05))) if pad else e < hw / 0.85):
                e += 0.05
            back = min(e, 0.45)
            c = (c[0] + u[0] * (e - back), c[1] + u[1] * (e - back))
            L = min(d - (e - back), back + 1.15)
            if L <= back + 0.2:
                continue
            z = pcbnew.ZONE(board)
            z.SetLayer(t.GetLayer()); z.SetNetCode(t.GetNetCode())
            z.SetPadConnection(pcbnew.ZONE_CONNECTION_FULL)
            z.SetMinThickness(mm(0.05)); z.SetLocalClearance(mm(0.2)); z.SetAssignedPriority(5)
            o = z.Outline(); o.NewOutline()
            for (x, y) in flare_poly(c, u, hw, w, L):
                o.Append(mm(x), mm(y))
            board.Add(z); count += 1
    print("flares:", count)


add_flares()
board.Save(OUT)
# the teardrops are small zones: fill them on the saved board (the filler needs a loaded board)
filled = pcbnew.LoadBoard(OUT)
pcbnew.ZONE_FILLER(filled).Fill(filled.Zones())
filled.Save(OUT)
print("wrote", OUT, "nets:", len(nets))
