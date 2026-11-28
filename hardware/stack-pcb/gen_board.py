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
TOP_LABEL = {"W_CS": "W5500", "W_MISO": "W5500", "W_SCLK": "W5500", "W_MOSI": "W5500"}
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
WROW = [("W_SCLK", "SCK"), ("W_MISO", "MISO"), ("W_CS", "CS"), ("+5V", "5V"), ("GND", "GND"), ("W_MOSI", "MOSI")]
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
        n = "GND" if ly < -10 else None              # back shell legs on ground, front legs only hold it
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
# C1 10 uF across the card's supply pins (VDD 4, VSS 6), on the pin side; CLK (5) passes under it
c1 = load(*C0805, "C1", 16.6, (PIN[4] + PIN[6]) / 2, rot=90, value="10uF", back=True)
by_pos(c1, ["+3V3", "GND"], 1)
# Long pads: each part takes either its SMD version (on the inner ends of the pads, where the gap is
# the SMD part's) or a leaded part laid flat on the board, its leads bent down onto the outer ends.
# The pads' outer ends are >= 8.2 mm apart: room for a 1/4 W resistor (0207) or a DO-41 diode.
def long_part(ref, value, back, pads, cx, cy):
    fp = new_fp(ref, value, cx, cy)
    for (num, x0, y0, x1, y1, n) in pads:
        q = smd_pad(fp, num, (x0 + x1) / 2, (y0 + y1) / 2, x1 - x0, y1 - y0, n, back)
        q.SetShape(pcbnew.PAD_SHAPE_ROUNDRECT); q.SetRoundRectRadiusRatio(0.3)
    return fp


# R3 10k: CS (2) to VDD (4), keeps the card deselected while the RP2040 boots; CMD (3) passes under it.
# Its GP14 pad runs up the empty strip beside the socket.
R3X, R3Y = 18.55, (PIN[2] + PIN[4]) / 2
r3 = long_part("R3", "10k", True, [("1", R3X - 0.7, 30.4, R3X + 0.7, R3Y - 0.4, "GP14"),
                                    ("2", R3X - 0.7, R3Y + 0.4, R3X + 0.7, R3Y + 1.6, "+3V3")], R3X, R3Y)
# D1 B5819W (SOD-123) or 1N5819 (DO-41), 1 A Schottky: 5 V in -> the stack's 5V; cathode (band) on the
# left. The Dreamcast's 3.3 V passes under it on its way to R2.
D1X, D1Y = 12.0, 31.6
d1 = long_part("D1", "B5819W", False, [("1", 8.1, D1Y - 0.6, D1X - 1.2, D1Y + 0.6, "+5V"),
                                       ("2", D1X + 1.2, D1Y - 0.6, 15.9, D1Y + 0.6, "VIN")], D1X, D1Y)
# R2 10k: the Dreamcast's 3.3 V -> GP29 (power sense), standing in the 3.3 V line's own column right
# below D1; TXD passes under it.
R2X, R2Y = 11.9, 36.0
r2 = long_part("R2", "10k", False, [("1", R2X - 0.7, 32.6, R2X + 0.7, R2Y - 0.4, "DC_3V3"),
                                    ("2", R2X - 0.7, R2Y + 0.4, R2X + 0.7, 40.8, "GP29")], R2X, R2Y)
# R1 1k: GP13 (the cable's RTS out) -> GP9 (DC CTS / clock sense). Through-hole, under the Zero, right
# below the bottom row: its body spans the tracks that fan out to the right-hand pins.
R1Y = Y9 + 2.75
# (a 1/8 W axial resistor, DIN0204, leads bent to 10.16 mm; its 1.6 mm body fits under the Zero)
r1 = new_fp("R1", "1k", XL + P + 5.08, R1Y)
tht_pad(r1, "1", XL + P, R1Y, "GP9", drill=0.8, size=1.4)
tht_pad(r1, "2", XL + 5 * P, R1Y, "GP13", drill=0.8, size=1.4)
for (a_, b_) in (((XL + P + 3.28, R1Y - 0.8), (XL + P + 6.88, R1Y - 0.8)), ((XL + P + 3.28, R1Y + 0.8), (XL + P + 6.88, R1Y + 0.8)),
                 ((XL + P + 3.28, R1Y - 0.8), (XL + P + 3.28, R1Y + 0.8)), ((XL + P + 6.88, R1Y - 0.8), (XL + P + 6.88, R1Y + 0.8))):
    add_line(a_[0], a_[1], b_[0], b_[1], pcbnew.F_Fab, 0.1)

# ---- the three vias the board needs: the second ground contact, the card's supply, the W5500's 5 V
VIAS = [(WC / 2 + SDX["6"], 8.4, "GND"), (WC / 2 + SDX["3"], 8.4, "GND"), (13.3, PIN[4], "+3V3"), (11.1, 30.2, "+5V")]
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
X = lambda k: XL + k * P            # column k of the rows (0 .. 6)
G = lambda k: XL + (k + 0.5) * P    # the gap right of column k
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
# card end and reaches the ribbon's GND hole. The five other lines get the contact face to themselves
# and a plane right under them. They ripple down to their ribbon holes like weed in a slow stream,
# all in step, each wave just deep enough that every line has the same length.
def card_strand(x0, x1, amp, y0=6.0, y1=YH, ya=9.4, yb=21.6, lean=-0.7, lam=4.6, step=0.35):
    pts = [(x0, y0)]
    nseg = int((yb - ya) / step)
    for i in range(nseg + 1):
        t = i / nseg
        y = ya + (yb - ya) * t
        e = t * t * t * (t * (6 * t - 15) + 10)
        env = math.sin(math.pi * t) ** 1.5
        x = x0 + (x1 - x0) * e + lean * math.sin(math.pi * t) + amp * env * math.sin(2 * math.pi * (y - ya) / lam)
        pts.append((x, y))
    pts.append((x1, y1))
    return pts


def plen(pts):
    return sum(math.dist(a[:2], b[:2]) for a, b in zip(pts, pts[1:]))


CARD_MAP = (("7", 0), ("5", 1), ("4", 2), ("2", 5), ("1", 6))
A0 = 0.55
target = max(plen(card_strand(CX[n], X(k), A0)) for n, k in CARD_MAP)
CARD_PTS = {}
for n, k in CARD_MAP:
    lo, hi = 0.0, 2.5
    for _ in range(40):                                 # the wave depth that gives the common length
        mid = (lo + hi) / 2
        (lo, hi) = (mid, hi) if plen(card_strand(CX[n], X(k), mid)) < target else (lo, mid)
    CARD_PTS[n] = card_strand(CX[n], X(k), lo)
    print(f"card line {n}: wave {lo:.3f} mm, length {plen(CARD_PTS[n]):.3f} mm")
for (n, _), (m, _) in zip(CARD_MAP, CARD_MAP[1:]):     # neighbours keep their distance
    d = min(math.dist(a, b) for a in CARD_PTS[n][1:-1] for b in CARD_PTS[m][1:-1])
    assert d > 0.55, (n, m, d)
for n, k in CARD_MAP:
    wire(SDN[n], B, SIG, [(q[0], q[1], 0.6) for q in CARD_PTS[n]])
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
YC = (YH + YW) / 2                  # the narrow channel between the two rows
# RXD: along the channel, down through the W5500 row, under the socket in a slow ripple, into GP11
wire("GP11", B, 0.2, [(X(0), YH), (X(0) + 1.0, YC, 0.6), (G(2), YC, 0.6), (G(2), YW + 1.0, 0.9),
                      (9.9, YW + 2.4, 2.0)] + wave(9.9, 31.0, 43.0) +
     [(9.9, 43.2, BIG), (X(3), 45.9, BIG), (X(3), Y9)])
# W5500 SCK, MISO, CS: under the socket as one rippling bundle, through the bottom row, then each
# peels into its pin with nested quarter circles
LANE = {"W_SCLK": 5.95, "W_MISO": 6.7, "W_CS": 7.45}
SRC = {"W_SCLK": X(0), "W_MISO": X(1), "W_CS": X(2)}
WALL = {"W_SCLK": G(0), "W_MISO": G(1) - 0.23, "W_CS": G(1) + 0.23}
BELOW = {"W_SCLK": G(0) + 0.075, "W_MISO": 6.5, "W_CS": 6.96}
PEEL = {"W_SCLK": (ypos(3), 1.0), "W_MISO": (ypos(2), 1.7), "W_CS": (ypos(1), 2.4)}
for nm in LANE:
    x = LANE[nm]
    head = [(SRC[nm], YW), (5.95, 28.0, 0.6)] if nm == "W_SCLK" else \
           [(SRC[nm], YW), (SRC[nm], YW + 0.9, 0.9), (x, YW + 2.6, 1.6)]
    dy = 0.35 if nm == "W_CS" else 0.0
    pts = head + wave(x, 31.0, 43.0) + \
          [(x, 43.4, 3.0), (WALL[nm], 46.1, 3.0), (WALL[nm], 51.6 + dy, BIG if nm == "W_SCLK" else 1.4)]
    if nm != "W_SCLK":
        pts += [(BELOW[nm], 53.4 + dy, 1.4)]
    yp, rp = PEEL[nm]
    pts += [(BELOW[nm], yp, rp), (XL, yp)]
    wire(nm, B, SIG, pts)
# ground: ribbon hole -> W5500 ground -> the socket's back leg -> a spine under the socket -> the card's
# VSS -> through the bottom row -> the stack's GND pin
wire("GND", B, GNDW, [(X(3), YH), (X(4), YW)])
wire("GND", B, GNDW, [(X(4), YW), (X(4), 28.6, 1.0), (14.1, 29.6, 1.0), (14.1, 30.175)])
wire("GND", B, GNDW, [(14.1, 30.175), (12.6, 30.175, 0.8), (12.6, 32.0, BIG), (12.3, 35.5, BIG),
                      (12.3, PIN[6], 0.6), (14.95, PIN[6])])
wire("GND", B, GNDW, [(G(3), PIN[6]), (G(3), Y9, 0), (G(3), ypos(2) - 2.6, 2.6), (XR, ypos(2))])
# the card's supply: pin 4 -> via to the label face; on this face C1 and R3 sit on the pin side
wire("+3V3", B, 0.4, [(14.95, PIN[4]), (13.3, PIN[4])])
wire("+3V3", B, 0.4, [(14.95, PIN[4]), (16.6, PIN[4]), (R3X, 38.155)])
wire("GND", B, GNDW, [(14.95, PIN[6]), (16.6, 40.392)])
# W5500 5 V: its hole to the via beside the diode
wire("+5V", B, PWR, [(X(3), YW), (X(3), 27.8, 1.0), (11.1, 29.3, 1.0), (11.1, 30.2)])
# the socket's signals fan out to the right, pass under R3 and C1, run down the edge as one bundle,
# then sweep in to the bottom row and the stack's pins
EDGE = {"GP14": 20.15, "GP15": 19.6, "GP26": 19.05, "GP28": 18.5}
wire("GP14", B, SIG, [(14.95, PIN[2]), (R3X, 36.155)])
wire("GP14", B, SIG, [(R3X, 36.155), (EDGE["GP14"], 36.155, 0.8), (EDGE["GP14"], 44.0, BIG), (XR, 46.2, BIG), (XR, Y9)])
wire("GP15", B, SIG, [(14.95, PIN[3]), (EDGE["GP15"], PIN[3], 0.6), (EDGE["GP15"], 43.6, BIG), (G(5), 46.3, BIG),
                      (G(5), 48.8, 1.0), (XR, ypos(8))])
GP26P = [(EDGE["GP26"], 40.6), (EDGE["GP26"], 43.3, 2.4), (G(4) + 0.23, 46.3, 2.4), (G(4) + 0.23, 49.0)]
GP28P = offset(GP26P, -0.46)         # heading down, -d is toward -x: the inside of the first bend
wire("GP26", B, SIG, [(14.95, PIN[5]), (EDGE["GP26"], PIN[5], 0.6)] + GP26P[:-1] +
     [(G(4) + 0.23, ypos(7), 0.9), (XR, ypos(7))])
wire("GP28", B, SIG, [(14.95, PIN[7]), (GP28P[0][0], PIN[7], 0.6)] + GP28P[1:-1] +
     [(GP28P[-1][0], ypos(5), 1.6), (XR, ypos(5))])

# -- red face (Zero side) -------------------------------------------------------------------------
# CTS: through the W5500 row's first gap, a long ripple past the socket's pegs, into GP9; GP9 -> R1
wire("GP9", F, SIG, [(X(1), YH), (G(0), YH + 1.3, 1.0), (G(0) + 0.1, YW + 2.0, BIG)] +
     wave(G(0) + 0.1, 30.0, 42.0) + [(G(0) + 0.1, 43.0, BIG), (X(1), 45.8, BIG), (X(1), Y9)])
wire("GP9", F, SIG, [(X(1), Y9), (X(1), R1Y)])
wire("GP13", F, SIG, [(X(5), Y9), (X(5), R1Y)])
# the Dreamcast's 3.3 V: under the diode, straight down into R2; R2 -> GP29 around the 3.3 V via
wire("DC_3V3", F, 0.3, [(X(2), YH), (G(2), YH + 1.3, 1.0), (G(2), YW + 0.9, BIG), (R2X, 29.4, BIG), (R2X, 33.2)])
wire("GP29", F, SIG, [(R2X, 37.1), (14.4, 37.1, 1.0), (14.4, 40.0, BIG), (13.04, 45.6, BIG), (13.04, Y9)])
# 5 V in -> diode -> the stack's 5 V; the W5500's 5 V joins at the via
wire("VIN", F, PWR, [(X(4), YH), (G(3), YH + 1.3, 1.0), (G(3), YW + 0.9, BIG), (14.2, 29.6, BIG), (14.2, 31.6)])
wire("+5V", F, PWR, [(11.1, 30.2), (10.45, 31.3)])
# TXD: down the right of the diode, then across under R2 and down into GP10
wire("GP10", F, SIG, [(X(5), YH), (G(4), YH + 1.3, 1.0), (G(4), YW + 0.9, 1.4), (16.3, 29.2, 1.4), (16.3, R2Y, 1.4),
                      (10.2, R2Y, 1.4), (10.2, 40.0, BIG), (X(2), 45.0, BIG), (X(2), Y9)])
# the card's 3.3 V from the via, down past R2, to the stack's 3V3
wire("+3V3", F, 0.4, [(13.3, PIN[4]), (13.3, 41.6, 4.0), (G(2), 46.4, 4.0), (G(2), Y9)])
# W5500 MOSI and RTS: down the right side, curving in to the bottom row
wire("W_MOSI", F, SIG, [(X(5), YW), (X(5), 37.0, BIG), (13.5, 45.4, BIG), (13.5, Y9)])
wire("GP12", F, SIG, [(X(6), YH), (X(6), 40.6, BIG), (X(4), 45.6, BIG), (X(4), Y9)])
# under the Zero: 5 V, 3.3 V, GP29 and MOSI leave the bottom row, pass under R1, gather into one
# bundle that ripples down the board, and peel off to the right-hand pins in nested quarter circles
BUN = {"W_MOSI": 13.9, "GP29": 13.0, "+3V3": 12.0, "+5V": 10.85}
TOPX = {"W_MOSI": 13.5, "GP29": 13.04, "+3V3": G(2), "+5V": G(1)}
PEELF = {"W_MOSI": (ypos(6), 1.4), "GP29": (ypos(4), 2.2), "+3V3": (ypos(3), 3.0), "+5V": (ypos(1), 3.9)}
WID = {"W_MOSI": SIG, "GP29": SIG, "+3V3": 0.4, "+5V": PWR}
for nm in BUN:
    yp, rp = PEELF[nm]
    pts = [(TOPX[nm], Y9), (TOPX[nm], 51.6, BIG), (BUN[nm], 54.0 if nm == "W_MOSI" else 55.6, BIG)]
    if nm != "W_MOSI":
        pts += wave(BUN[nm], 56.6, yp - 1.0)
    pts += [(BUN[nm], yp, rp), (XR, yp)]
    wire(nm, F, WID[nm], pts)
# 5 V from the diode, down the left of the socket zone to the bottom row
wire("+5V", F, PWR, [(8.7, D1Y), (G(1), 33.4, BIG)] + wave(G(1), 35.0, 43.0) +
     [(G(1), Y9)])

# ---- silkscreen -------------------------------------------------------------------------------------
add_text("DC-PicoLink", 13.4, 12.6, 1.2, bold=True)
add_text("SD adapter end", 13.4, 14.4, 0.8)
add_text("1.6 mm ENIG", 13.4, 15.9, 0.8)
add_text("R1 1k   R2 R3 10k", 13.4, 17.5, 0.6)
add_text("C1 10u   D1 B5819W/1N5819", 13.4, 18.6, 0.6)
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
add_text("D1", 14.55, 33.0, 0.6)
add_line(10.95, D1Y - 0.7, 10.95, D1Y + 0.7, pcbnew.F_SilkS, 0.2)     # the diode's band: cathode left
add_text("R2", 10.0, 34.0, 0.6)
add_text("R1", 12.0, R1Y, 0.6)
for k, line in enumerate(("Zero", "face up", "", "z cut under", "e ESP32 pin,", "cut on top")):
    if line:
        add_text(line, WC / 2, ypos(8) + 2.4 + k * 1.6, 0.8 if k < 2 else 0.6, bold=(k == 0))
add_text("USB end", WC / 2, L - 1.4, 0.7)
for i in range(8):                                   # position 9 is the bottom row, numbered below
    dx = 4.6 if i == 7 else 2.9                      # row 8: clear of R1's pads
    add_text(TOP_LABEL.get(ZR[i], ZR[i].replace("+", "")), XR - dx, ypos(i + 1), 0.6)
    add_text(TOP_LABEL.get(ZL[i], ZL[i].split("_")[0]), XL + dx, ypos(i + 1), 0.6)
for k, n in enumerate(["GP8"] + BOT + ["GP14"]):
    add_text(n[2:], XL + k * P, Y9 - 1.45, 0.6)
# bottom face (mirrored text)
for k, line in enumerate(("ESP32", "face down")):
    add_text(line, WC / 2, ypos(7) + k * 1.6, 0.8, layer=pcbnew.B_SilkS, mirror=True, bold=(k == 0))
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
