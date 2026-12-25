#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""Writes the small Dublin profile for the vatSys tests: make.py OUTDIR (one new directory, `openfsd Dublin`).

Written for openfsd; nothing is copied from another profile. Positions are rough: for tests, not for flying
or controlling. It names no web address, so the client downloads nothing on its account."""
import math, os, sys

LAT, LON = 53.4213, -6.2701  # EIDW

def dms(v, width):
    s = "+" if v >= 0 else "-"
    t = round(abs(v) * 3600, 2)
    d, t = divmod(t, 3600)
    m, x = divmod(t, 60)
    return "%s%0*d%02d%05.2f" % (s, width, d, m, x)

def p(lat, lon):
    return dms(lat, 2) + dms(lon, 3)

def ring(lat, lon, nm, n=36):
    return "/".join(p(lat + nm / 60 * math.cos(2 * math.pi * i / n), lon + nm / 60 / math.cos(math.radians(lat)) * math.sin(2 * math.pi * i / n))
                    for i in range(n + 1))

RUNWAYS = [("10L", 53.4374, -6.2892), ("28R", 53.4352, -6.2423), ("10R", 53.4225, -6.2898), ("28L", 53.4202, -6.2503), ("16", 53.4369, -6.2620), ("34", 53.4199, -6.2499)]
FIXES = {"DUB": (53.4999, -6.3069), "LIFFY": (53.48, -5.50), "BAGSO": (53.68, -5.50), "ABLIN": (52.78, -5.35), "VATRY": (52.55, -5.50), "SUTEX": (52.82, -6.65),
         "PELIG": (52.62, -6.88), "INKUR": (53.03, -7.10), "NEVRI": (53.38, -7.10), "BAMLI": (53.95, -6.95), "ROTEV": (53.92, -6.00), "PESIT": (53.35, -6.90)}
AIRPORTS = {"EIDW": ("Dublin", LAT, LON, 242), "EINN": ("Shannon", 52.7020, -8.9248, 46), "EICK": ("Cork", 51.8413, -8.4911, 502), "EGLL": ("London Heathrow", 51.4706, -0.4619, 83),
            "EGPH": ("Edinburgh", 55.9500, -3.3725, 136), "EGAA": ("Belfast Aldergrove", 54.6575, -6.2158, 268)}
SECTORS = [  # name, full name, frequency, volumes, sectors it also covers, type of position, range
    ("EIDW_DEL", "DUBLIN DELIVERY", "121.875", "", "", 20),
    ("EIDW_GND", "DUBLIN GROUND", "121.800", "", "EIDW_DEL", 20),
    ("EIDW_TWR", "DUBLIN TOWER", "118.600", "EIDW_TWR", "EIDW_GND,EIDW_DEL", 40),
    ("EIDW_APP", "DUBLIN APPROACH", "119.550", "EIDW_APP", "EIDW_TWR,EIDW_GND,EIDW_DEL", 80),
    ("EIDW_CTR", "DUBLIN CONTROL", "124.650", "EIDW_CTR", "EIDW_APP,EIDW_TWR,EIDW_GND,EIDW_DEL", 180),
    ("EISN_CTR", "SHANNON CONTROL", "127.500", "EISN_CTR", "", 250)]

def x(text):
    return text.replace("&", "&amp;").replace("<", "&lt;").replace('"', "&quot;")

files = {}
files["Profile"] = '<Profile Name="openfsd Dublin" FullName="openfsd Dublin">\n  <Version AIRAC="2601" Revision="a" PublishDate="20261223" UpdateURL="" />\n</Profile>'
files["Airspace"] = "<Airspace>\n  <SystemRunways>\n    <Airport Name=\"EIDW\">\n" + "".join('      <Runway Name="%s" DataRunway="%s"/>\n' % (r[0], r[0]) for r in RUNWAYS) + "    </Airport>\n  </SystemRunways>\n" \
    + "  <Intersections>\n" + "".join('    <Point Name="%s" Type="%s">%s</Point>\n' % (n, 'Navaid" NavaidType="VOR' if n == "DUB" else "Fix", p(*c)) for n, c in FIXES.items()) + "  </Intersections>\n" \
    + "  <Airports>\n" + "".join('    <Airport ICAO="%s" FullName="%s" Position="%s" Elevation="%d">%s</Airport>\n' % (i, a[0], p(a[1], a[2]), a[3],
        "".join('<Runway Name="%s" Position="%s"/>' % (r[0], p(r[1], r[2])) for r in RUNWAYS) if i == "EIDW" else "") for i, a in AIRPORTS.items()) + "  </Airports>\n" \
    + "  <Airways>\n    <Airway Name=\"Q36\">PESIT/DUB/LIFFY</Airway>\n    <Airway Name=\"M145\">INKUR/PESIT/BAMLI</Airway>\n  </Airways>\n</Airspace>"
files["Volumes"] = "<Volumes>\n" + "".join('  <Boundary Name="%s">%s</Boundary>\n' % (n, b) for n, b in (
        ("TWR", ring(LAT, LON, 8)), ("APP", ring(LAT, LON, 45)), ("DUB", "/".join(p(*c) for c in ((54.42, -8.17), (54.42, -5.50), (52.33, -5.50), (52.33, -8.17), (54.42, -8.17)))),
        ("SNN", "/".join(p(*c) for c in ((54.42, -15.0), (54.42, -8.17), (52.33, -8.17), (52.33, -5.50), (51.0, -8.0), (51.0, -15.0), (54.42, -15.0)))))) \
    + "".join('  <Volume Name="%s" LowerLimit="%d" UpperLimit="%d"><Boundaries>%s</Boundaries></Volume>\n' % v for v in (
        ("EIDW_TWR", 0, 3000, "TWR"), ("EIDW_APP", 0, 14500, "APP"), ("EIDW_CTR", 0, 66000, "DUB"), ("EISN_CTR", 0, 66000, "SNN"))) + "</Volumes>"
files["Sectors"] = "<Sectors>\n" + "".join('  <Sector FullName="%s" Frequency="%s" Callsign="%s" Name="%s">%s%s</Sector>\n' % (f, q, n, n,
        "<Volumes>%s</Volumes>" % v if v else "", "<ResponsibleSectors>%s</ResponsibleSectors>" % r if r else "") for n, f, q, v, r, _ in SECTORS) + "</Sectors>"
files["Positions"] = "<Positions>\n" + "".join('''  <Position Name="%s" Type="ASD" DefaultCenter="%s" DefaultRange="%d" MagneticVariation="-2.0" VisibilityRange="%d">
    <Maps><Map Name="AIRPORT"/><Map Name="FIXES"/><Map Name="BOUNDARIES"/></Maps>
    <ATIS><Editor Airport="EIDW" Frequency="124.525"/><Window Airport="EIDW"/></ATIS>
    <Strips><Window Type="ADEP" Beacon="EIDW" Visible="true"/><Window Type="ADES" Beacon="EIDW" Visible="true"/></Strips>
    <ControllerInfo><Line>%s</Line><Line>openfsd test profile</Line></ControllerInfo>
    <Sectors>%s</Sectors>
    <ArrivalLists><Airport Name="EIDW"/></ArrivalLists>
  </Position>
''' % (n, p(LAT, LON), g, min(600, max(20, g)), f, "".join('<Sector Name="%s"/>' % s for s in [n] + [t for t in r.split(",") if t])) for n, f, _, _, r, g in SECTORS) + "</Positions>"
files["Radars"] = "<Radars>\n" + "".join('  <Radar Name="Dublin %s" Type="%s" Elevation="80" MaxRange="255"><Lat>+53.4250</Lat><Long>-006.2700</Long></Radar>\n' % (t, t) for t in ("PRI", "SSR_ModeS")) + "</Radars>"
files["DefaultJurisdiction"] = '''<DefaultJurisdiction>
  <RuleSets>
    <RuleSet Name="EIDW_DEPS">
      <Rules>
        <Departure Values="EIDW"><Rules><Default><AssignSector Order="EIDW_DEL,EIDW_GND,EIDW_TWR,EIDW_APP,EIDW_CTR"/></Default></Rules></Departure>
      </Rules>
    </RuleSet>
  </RuleSets>
</DefaultJurisdiction>'''
files["RestrictedAreas"] = "<RestrictedAreas><Areas></Areas></RestrictedAreas>"
files["Colours"] = "<Colours />"  # must exist: only then come the client's default colours
files["DEM"] = "<DEM />"
files["MET"] = "<MET><ProductTypes></ProductTypes></MET>"
files["Misc"] = '<Misc><RVSMBand Lower="29000" Upper="41000"/><Transition Altitude="5000"/><RVSMStatus FAAEquipment="L, W, Z" ICAOEquipment="W"/>' \
    '<ADSBStatus FAAEquipment="L, G" ICAOEquipment="E, B1, B2, L" Remark="ADSB"/><LATCValues>20, 40, 60, 100, 160</LATCValues></Misc>'
files["AlertParameters"] = '''<AlertParameters>
  <ConflictAlerts>
    <STCA Name="DUB" LateralNM="3.0" SecondsLookahead="60" AlertPriority="1">
      <Vertical LowerLevel="0" UpperLevel="99999" Height="900" HeightWithRVSM="900"/>
      <Volumes>EIDW_APP,EIDW_CTR</Volumes>
    </STCA>
    <MTCA Name="DUB" LateralNM="5.0" SecondsLookahead="240" AlertPriority="3">
      <Vertical LowerLevel="10000" UpperLevel="99999" Height="900" HeightWithRVSM="900"/>
      <Volumes>EIDW_CTR</Volumes>
    </MTCA>
  </ConflictAlerts>
  <EMG SSRCode="7700" AlertPriority="2"/>
  <RAD SSRCode="7600" AlertPriority="2"/>
  <RAM WaypointNodeRadius="10" CorridorWidth="10" AirportRadius="25" AlertPriority="4"/>
  <CLAM AltitudeDeviation="300" MinutesMaintaining="10" AlertPriority="4"/>
</AlertParameters>'''
files["CPDLC"] = '<Messages><Category name="QUICK_OPTIONS"><Message Response="WU">CLIMB TO AND MAINTAIN [LEVEL]</Message><Message Response="WU">CONTACT [UNIT] [FREQUENCY]</Message></Category></Messages>'
files["SSRAssignment"] = '''<SSRAssignment>
  <Bin><Rule Excluded="true"/><Codes>7500,7600,7700,7000,2000,1200</Codes></Bin>
  <Bin><Rule Departure="EI\\w{2}"/><Codes Start="6201" End="6277"/></Bin>
  <Bin><Rule Callsign="\\w+"/><Codes Start="4101" End="4177"/></Bin>
</SSRAssignment>'''
files["ATIS"] = "<ATIS>\n  <Frequencies><Frequency Airport=\"EIDW\" Frequency=\"124.525\"/></Frequencies>\n  <Translations>" + "".join('<Translation String="%s" Spoken="%s"/>' % t for t in (
        ("ATIS", "information"), ("EIDW", "Dublin"), ("RWY", "runway"), ("KT", "knots"), ("CLD", "cloud"), ("VIS", "visibility"), ("TMP", "temperature"), ("QNH", "Q N H"))) \
    + "</Translations>\n  <Editor>\n" + "".join('    <Input name="%s" NameIsSpoken="true" InputType="Edit"/>\n' % n for n in ("RWY", "WIND", "VIS", "CLD", "TMP", "QNH")) + "  </Editor>\n</ATIS>"

def item(kind, left="", middle="", right="", colour="", pad=0):
    a = "".join(' %s="%s"' % kv for kv in (("Colour", colour), ("LeftClick", left), ("MiddleClick", middle), ("RightClick", right), ("LeftPadding", pad or "")) if kv[1])
    return '<Item Type="LABEL_ITEM_%s"%s/>' % (kind, a)
ALERT = [item("CPROMPT", middle="Label_CPrompt", colour="CFLHighlight"), item("EMERG", middle="Label_Emerg", colour="Emergency", pad=1), item("WARNING", middle="Label_Warning", colour="Warning", pad=1)]
ACID = [item("ACID", "Label_ACID_Menu", "Label_Extend_Toggle"), item("WAKETURBCAT", pad=1)]
LEVEL = [item("LEVEL", "Label_PRL_Popup", right="Label_Move"), item("VERTICALINDICATOR"), item("CFL", "Label_CFL_Popup", "Label_NewCFL_Toggle", colour="CFLHighlight"), item("GROUNDSPEED", pad=1)]
MORE = [item("ADES"), item("ATYPE", pad=1)]
DATA = [item("OPDATA", "Label_OpData_Popup")]
files["Labels"] = "<Labels>\n" + "".join('  <Label Type="%s" MaximumWidth="11" LabelRectangle="%s">\n%s  </Label>\n' % (t, box, "".join("    <DataLine>%s</DataLine>\n" % "".join(l) for l in lines)) for t, box, lines in (
    ("Limited", "None", [ALERT[1:], ACID[:1], LEVEL[:1]]), ("Quicktag", "Default", [ALERT, ACID, LEVEL, DATA]), ("Normal", "Default", [ALERT, ACID, LEVEL, DATA]),
    ("Extended", "Default", [ALERT, ACID, LEVEL, MORE, DATA]), ("GroundAir", "None", [ALERT[1:], ACID, LEVEL[:2], MORE]), ("GroundLimited", "None", [ALERT[1:], ACID[:1]]),
    ("GroundDeparture", "None", [ALERT[1:], ACID, MORE, DATA]), ("GroundArrival", "None", [ALERT[1:], ACID, MORE, DATA]))) + "</Labels>"
CLIMB = "N0160,N0250,N0290,N0290,M074,M078,M078"
files["Performance"] = '<Performances>\n' + "".join('''  <PerformanceData PerfCat="%s" TakeoffSpeed="%s" MaxSpeed="%s" MaxAlt="%s" Mach1="False" IsJet="%s">
    <Types>%s</Types>
    <Values Levels="%s"><ClimbRates>%s</ClimbRates><DescentRates>%s</DescentRates><CruiseSpeeds>%s</CruiseSpeeds><ClimbSpeeds>%s</ClimbSpeeds><DescentSpeeds>%s</DescentSpeeds></Values>
  </PerformanceData>
''' % v for v in (
    ("M", "145", "350", "410", "True", "A319/M,A320/M,A321/M,A20N/M,B737/M,B738/M,B38M/M,E190/M,B763/H,A333/H,B772/H,A388/J", "20,50,100,200,300,350,410",
        "2500,2500,2500,2200,1800,1200,0700", "0700,1000,1500,2200,2500,2500,2000", "N0220,N0250,N0300,N0390,N0450,N0450,N0450", CLIMB, CLIMB),
    ("L", "060", "140", "140", "False", "C172/L,C152/L,P28A/L,SR22/L", "20,50,100", "0700,0600,0400", "0500,0500,0500", "N0110,N0110,N0110", "N0075,N0075,N0075", "N0100,N0100,N0100"))) + "</Performances>"
files["Maps/AIRPORT"] = '<Maps>\n  <Map Type="System" Name="AIRPORT" Priority="3" Center="%s">\n' % p(LAT, LON) + "".join('    <Line Name="%s/%s" Width="2">%s/%s</Line>\n' % (a[0], b[0], p(a[1], a[2]), p(b[1], b[2]))
        for a, b in zip(RUNWAYS[::2], RUNWAYS[1::2])) + "  </Map>\n</Maps>"
files["Maps/BOUNDARIES"] = '<Maps>\n  <Map Type="System2" Name="BOUNDARIES" Priority="2">\n    <Line Name="TWR">%s</Line>\n    <Line Name="APP">%s</Line>\n    <Line Name="DUB">%s</Line>\n  </Map>\n</Maps>' % (
    ring(LAT, LON, 8), ring(LAT, LON, 45), "/".join(p(*c) for c in ((54.42, -8.17), (54.42, -5.50), (52.33, -5.50), (52.33, -8.17), (54.42, -8.17))))
files["Maps/FIXES"] = '<Maps>\n  <Map Type="System" Name="FIXES" Priority="4">\n    <Symbol Type="HollowTriangle">%s</Symbol>\n    <Label HasLeader="false">%s</Label>\n  </Map>\n</Maps>' % (
    "".join('<Point>%s</Point>' % n for n in FIXES), "".join('<Point Name="%s">%s</Point>' % (n, n) for n in FIXES))

out = os.path.join(sys.argv[1], "openfsd Dublin")
os.makedirs(os.path.join(out, "Maps"))
for name, body in files.items():
    with open(os.path.join(out, name + ".xml"), "w", encoding="utf-8", newline="\r\n") as f:
        f.write('<?xml version="1.0" encoding="utf-8"?>\n<!-- openfsd test profile, written by make.py. Not for real use. -->\n' + body + "\n")
print(out)
