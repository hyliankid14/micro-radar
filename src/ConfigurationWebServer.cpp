#include "ConfigurationWebServer.h"
#include "AircraftManager.h"
#include <ESPmDNS.h>
#include <ArduinoJson.h>
#include <algorithm>

static const char CONFIG_HTML[] PROGMEM = R"RAWHTML(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0, maximum-scale=1.0">
<title>Sky Frame — Flight Tracker Remote & Setup</title>
<style>
  :root {
    --bg: #0b111c;
    --card: #121c2e;
    --card-alt: #17243b;
    --border: #253f63;
    --accent: #00e5ff;
    --accent-dim: rgba(0, 229, 255, 0.14);
    --pin: #ff46d2;
    --text: #ebf5ff;
    --muted: #7f9bbd;
    --success: #2ee59d;
    --warn: #ffb900;
  }
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body {
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, Helvetica, Arial, sans-serif;
    background: var(--bg);
    color: var(--text);
    line-height: 1.45;
    padding-bottom: 40px;
  }
  header {
    background: linear-gradient(135deg, #13223b 0%, #0d1626 100%);
    border-bottom: 1px solid var(--border);
    padding: 16px 18px;
    display: flex;
    align-items: center;
    justify-content: space-between;
    position: sticky;
    top: 0;
    z-index: 20;
  }
  .brand-title { font-size: 1.15rem; font-weight: 700; letter-spacing: 0.04em; color: #fff; }
  .brand-sub { font-size: 0.78rem; color: var(--accent); }
  .pill-live {
    background: var(--accent-dim);
    border: 1px solid var(--accent);
    color: var(--accent);
    padding: 4px 10px;
    border-radius: 999px;
    font-size: 0.75rem;
    font-weight: 600;
  }
  .tabs {
    display: flex;
    max-width: 720px;
    margin: 14px auto 0;
    padding: 0 14px;
    gap: 8px;
  }
  .tab-btn {
    flex: 1;
    background: var(--card);
    border: 1px solid var(--border);
    color: var(--muted);
    padding: 11px 12px;
    border-radius: 10px;
    font-weight: 600;
    font-size: 0.9rem;
    cursor: pointer;
    transition: all 0.15s;
  }
  .tab-btn.active {
    background: var(--accent);
    color: #07101c;
    border-color: var(--accent);
  }
  .container { max-width: 720px; margin: 14px auto; padding: 0 14px; }
  .card {
    background: var(--card);
    border: 1px solid var(--border);
    border-radius: 12px;
    padding: 16px;
    margin-bottom: 14px;
  }
  .card-title {
    font-size: 0.82rem;
    text-transform: uppercase;
    letter-spacing: 0.08em;
    color: var(--accent);
    font-weight: 700;
    margin-bottom: 12px;
    display: flex;
    justify-content: space-between;
    align-items: center;
  }
  .grid-3 { display: grid; grid-template-columns: repeat(3, 1fr); gap: 8px; }
  .grid-views { display: grid; grid-template-columns: repeat(auto-fit, minmax(150px, 1fr)); gap: 8px; }
  .grid-5 { display: grid; grid-template-columns: repeat(auto-fit, minmax(120px, 1fr)); gap: 8px; }
  .grid-2 { display: grid; grid-template-columns: 1fr 1fr; gap: 10px; }
  @media (max-width: 520px) {
    .grid-3 { grid-template-columns: 1fr; }
    .grid-2 { grid-template-columns: 1fr; }
  }
  .choice-btn {
    background: var(--card-alt);
    border: 1px solid var(--border);
    color: var(--text);
    padding: 11px 10px;
    border-radius: 9px;
    font-size: 0.85rem;
    font-weight: 600;
    cursor: pointer;
    text-align: center;
    transition: all 0.15s;
  }
  .choice-btn.active {
    border-color: var(--accent);
    background: var(--accent-dim);
    color: var(--accent);
    box-shadow: 0 0 0 1px var(--accent);
  }
  .swatch-dot {
    display: inline-block;
    width: 10px;
    height: 10px;
    border-radius: 50%;
    margin-right: 6px;
    vertical-align: middle;
  }
  .row-input { display: flex; gap: 8px; align-items: center; }
  input[type="range"] { width: 100%; accent-color: #00c3ff; }
  input[type="text"], input[type="number"], input[type="password"], select {
    width: 100%;
    background: #0a101b;
    border: 1px solid var(--border);
    color: var(--text);
    padding: 10px 12px;
    border-radius: 8px;
    font-size: 0.92rem;
  }
  input:focus, select:focus { outline: none; border-color: var(--accent); }
  label { display: block; font-size: 0.82rem; color: var(--muted); margin-bottom: 4px; }
  .field { margin-bottom: 12px; }
  .btn {
    background: var(--accent);
    color: #06101c;
    border: none;
    padding: 10px 16px;
    border-radius: 8px;
    font-weight: 700;
    font-size: 0.9rem;
    cursor: pointer;
    white-space: nowrap;
  }
  .btn-secondary {
    background: var(--card-alt);
    color: var(--text);
    border: 1px solid var(--border);
  }
  .btn-pin {
    background: var(--pin);
    color: #fff;
  }
  .flight-list { display: flex; flex-direction: column; gap: 8px; }
  .flight-item {
    background: var(--card-alt);
    border: 1px solid var(--border);
    border-radius: 9px;
    padding: 10px 12px;
    display: flex;
    justify-content: space-between;
    align-items: center;
    cursor: pointer;
    transition: border-color 0.15s;
  }
  .flight-item.selected { border-color: var(--accent); background: var(--accent-dim); }
  .flight-item.pinned { border-color: var(--pin); }
  .f-main { font-weight: 700; font-size: 0.95rem; color: #fff; }
  .f-sub { font-size: 0.78rem; color: var(--muted); }
  .f-right { text-align: right; font-size: 0.82rem; }
  .f-dist { font-weight: 700; color: var(--accent); }
  .badge {
    display: inline-block;
    padding: 2px 6px;
    border-radius: 4px;
    font-size: 0.7rem;
    font-weight: 700;
    margin-left: 6px;
    background: var(--border);
    color: #fff;
  }
  .badge-pin { background: var(--pin); }
  .stats-strip {
    display: grid;
    grid-template-columns: repeat(3, 1fr);
    gap: 8px;
    text-align: center;
  }
  .stat-box {
    background: var(--card-alt);
    border: 1px solid var(--border);
    border-radius: 8px;
    padding: 8px;
  }
  .stat-val { font-size: 1.1rem; font-weight: 700; color: var(--accent); }
  .stat-lbl { font-size: 0.72rem; color: var(--muted); }
  .check-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(150px, 1fr)); gap: 10px; }
  .check-item {
    display: flex;
    align-items: center;
    gap: 8px;
    background: var(--card-alt);
    padding: 9px 12px;
    border-radius: 8px;
    border: 1px solid var(--border);
    font-size: 0.85rem;
    color: var(--text);
    cursor: pointer;
  }
  .toast {
    position: fixed;
    bottom: 16px;
    left: 50%;
    transform: translateX(-50%);
    background: var(--success);
    color: #04120c;
    padding: 10px 20px;
    border-radius: 999px;
    font-weight: 700;
    font-size: 0.88rem;
    box-shadow: 0 6px 20px rgba(0,0,0,0.45);
    display: none;
    z-index: 50;
  }
  .welcome-banner {
    background: var(--accent-dim);
    border: 1px solid var(--accent);
    border-radius: 10px;
    padding: 12px 14px;
    margin-bottom: 14px;
    font-size: 0.88rem;
  }
  .geo-results { display: flex; flex-direction: column; gap: 6px; margin-bottom: 10px; }
  .geo-item {
    background: var(--card-alt);
    border: 1px solid var(--border);
    border-radius: 8px;
    padding: 8px 12px;
    font-size: 0.84rem;
    cursor: pointer;
    display: flex;
    justify-content: space-between;
  }
  .geo-item:hover { border-color: var(--accent); }
  details.adv-card summary {
    cursor: pointer;
    font-size: 0.82rem;
    text-transform: uppercase;
    letter-spacing: 0.08em;
    color: var(--accent);
    font-weight: 700;
    list-style: none;
  }
  .hidden { display: none !important; }
</style>
</head>
<body>

<header>
  <div>
    <div class="brand-title" id="hdr-title">SKY FRAME</div>
    <div class="brand-sub" id="hdr-sub">AvioFrame Edition · Live Controller</div>
  </div>
  <div class="pill-live" id="hdr-count">0 Airborne</div>
</header>

<div class="tabs">
  <button class="tab-btn active" id="tabBtnRemote" onclick="switchTab('remote')">Live Remote & Flights</button>
  <button class="tab-btn" id="tabBtnSetup" onclick="switchTab('setup')">Setup & Personalize</button>
</div>

<!-- TAB 1: LIVE REMOTE CONTROL -->
<div class="container" id="tab-remote">

  <div class="card">
    <div class="card-title">
      <span>Display View Mode</span>
      <span style="font-size:0.74rem;color:var(--muted)">Switches screen instantly</span>
    </div>
    <div class="grid-views">
      <button class="choice-btn" id="view-radar" onclick="sendControl({view:'radar'})">Radar + Spotter Card</button>
      <button class="choice-btn" id="view-board" onclick="sendControl({view:'board'})">Departure Board</button>
      <button class="choice-btn" id="view-poster" onclick="sendControl({view:'poster'})">Portrait Poster</button>
      <button class="choice-btn" id="view-ticket" onclick="sendControl({view:'ticket'})">Boarding Pass</button>
      <button class="choice-btn" id="view-clock" onclick="sendControl({view:'clock'})">Ambient Clock</button>
    </div>
  </div>

  <div class="card">
    <div class="card-title">
      <span>Color Theme</span>
      <button class="btn btn-secondary" style="padding:4px 10px;font-size:0.75rem" onclick="sendControl({toggleStats:'1'})">Toggle Stats Overlay</button>
    </div>
    <div class="grid-5">
      <button class="choice-btn" id="theme-gallery" onclick="sendControl({theme:'gallery'})"><span class="swatch-dot" style="background:#f4f0e8;border:1px solid #c6302c"></span>Gallery Light</button>
      <button class="choice-btn" id="theme-cockpit" onclick="sendControl({theme:'cockpit'})"><span class="swatch-dot" style="background:#00e5ff"></span>Midnight Cockpit</button>
      <button class="choice-btn" id="theme-solari" onclick="sendControl({theme:'solari'})"><span class="swatch-dot" style="background:#ffb220"></span>Split-Flap Amber</button>
      <button class="choice-btn" id="theme-blueprint" onclick="sendControl({theme:'blueprint'})"><span class="swatch-dot" style="background:#1c4e9c;border:1px solid #fff"></span>Blueprint</button>
      <button class="choice-btn" id="theme-radar" onclick="sendControl({theme:'radar'})"><span class="swatch-dot" style="background:#00ff3c"></span>Classic Radar</button>
    </div>
  </div>

  <div class="card">
    <div class="card-title">
      <span>Track a Specific Flight (Partner Flight Pin)</span>
      <span id="pin-status" style="font-size:0.74rem;color:var(--pin)"></span>
    </div>
    <p style="font-size:0.8rem;color:var(--muted);margin-bottom:10px">
      Lock onto any flight worldwide by Flight Number / Callsign (e.g. <b>BA117</b>, <b>BAW117</b>, <b>U28412</b>) or Tail Registration (<b>G-XWBA</b>) — even outside your local radar radius.
    </p>
    <div class="row-input">
      <input type="text" id="pin-input" placeholder="e.g. BA117 or G-XWBA" style="text-transform:uppercase">
      <button class="btn btn-pin" onclick="pinFlight()">Pin Flight</button>
      <button class="btn btn-secondary" onclick="clearPin()">Clear</button>
    </div>
  </div>

  <div class="card">
    <div class="card-title">
      <span>Radar Range & Session Spotter Stats</span>
      <span id="rad-label" style="color:var(--text)">69 mi</span>
    </div>
    <div class="row-input" style="margin-bottom:14px">
      <button class="btn btn-secondary" onclick="sendControl({radiusDelta:'-0.15'})">Zoom In (+)</button>
      <input type="range" id="rad-slider" min="10" max="200" step="5" value="69" style="flex:1" onchange="setRangeFromSlider(this.value)">
      <button class="btn btn-secondary" onclick="sendControl({radiusDelta:'0.15'})">Zoom Out (-)</button>
    </div>
    <div class="stats-strip">
      <div class="stat-box">
        <div class="stat-val" id="st-active">0</div>
        <div class="stat-lbl">In Range Now</div>
      </div>
      <div class="stat-box">
        <div class="stat-val" id="st-total">0</div>
        <div class="stat-lbl">Spotted Today</div>
      </div>
      <div class="stat-box">
        <div class="stat-val" id="st-closest">---</div>
        <div class="stat-lbl" id="st-closest-call">Closest Flyover</div>
      </div>
    </div>
  </div>

  <div class="card">
    <div class="card-title">
      <span>Screen Brightness & Sleep</span>
      <span id="br-label" style="color:var(--text)">80%</span>
    </div>
    <div class="row-input">
      <input type="range" id="br-slider" min="5" max="100" step="5" value="80" style="flex:1"
             oninput="document.getElementById('br-label').textContent=this.value+'%'"
             onchange="sendControl({brightness:this.value})">
      <button class="btn btn-secondary" id="sleep-btn" onclick="toggleSleep()">Sleep Screen</button>
    </div>
  </div>

  <div class="card">
    <div class="card-title">
      <span>Live Flights Overhead (Tap to Show on Screen)</span>
      <button class="btn btn-secondary" style="padding:4px 10px;font-size:0.75rem" onclick="refreshStatus()">Refresh</button>
    </div>
    <div class="flight-list" id="flight-list">
      <div style="color:var(--muted);font-size:0.85rem;text-align:center;padding:16px">Loading live aircraft...</div>
    </div>
  </div>

  <details class="card adv-card">
    <summary>Live Frame Snapshot</summary>
    <p style="font-size:0.8rem;color:var(--muted);margin:10px 0">Capture what is currently displayed on your Sky Frame.</p>
    <div class="row-input" style="margin-bottom:10px">
      <button type="button" class="btn" onclick="captureSnap()">Capture Current Screen</button>
      <a id="snap-dl" class="btn btn-secondary hidden" download="skyframe.bmp">Download BMP</a>
    </div>
    <img id="snap-img" class="hidden" style="width:100%;border-radius:8px;border:1px solid var(--border)" alt="Sky Frame Snapshot">
  </details>

</div>

<!-- TAB 2: SETUP & GIFT PERSONALIZATION -->
<div class="container hidden" id="tab-setup">
  <div id="setup-welcome" class="welcome-banner hidden">
    <b>Welcome to your Sky Frame!</b> Set your home city below (and optionally personalize your title) then tap <b>Save &amp; Apply Immediately</b> to start tracking live flights overhead.
  </div>
  <form id="cfgForm" onsubmit="saveConfig(event)">

    <div class="card">
      <div class="card-title">
        <span>1. Easy Home Location Setup</span>
      </div>
      <div class="row-input" style="margin-bottom:10px">
        <input type="text" id="city-search" placeholder="Search city, town, or postcode (e.g. Bristol, 90210)" onkeydown="if(event.key==='Enter'){event.preventDefault();searchLocation();}">
        <button type="button" class="btn" onclick="searchLocation()">Search</button>
      </div>
      <div id="geo-results" class="geo-results hidden"></div>
      <div class="row-input" style="margin-bottom:12px;flex-wrap:wrap">
        <button type="button" id="gps-btn" class="btn btn-secondary hidden" onclick="usePhoneGps()">Use Phone GPS</button>
        <select id="city-preset" onchange="applyCityPreset(this.value)" style="flex:1;min-width:190px">
          <option value="">Or pick a major airport preset...</option>
          <option value="51.4700,-0.4543">London Heathrow (LHR)</option>
          <option value="51.1537,-0.1821">London Gatwick (LGW)</option>
          <option value="53.3537,-2.2750">Manchester (MAN)</option>
          <option value="55.9508,-3.3615">Edinburgh (EDI)</option>
          <option value="51.3827,-2.7191">Bristol (BRS)</option>
          <option value="52.4539,-1.7480">Birmingham (BHX)</option>
          <option value="53.4213,-6.2701">Dublin (DUB)</option>
          <option value="49.0097,2.5479">Paris Charles de Gaulle (CDG)</option>
          <option value="52.3105,4.7683">Amsterdam Schiphol (AMS)</option>
          <option value="50.0379,8.5622">Frankfurt (FRA)</option>
          <option value="48.3537,11.7750">Munich (MUC)</option>
          <option value="47.4582,8.5555">Zurich (ZRH)</option>
          <option value="40.4983,-3.5676">Madrid Barajas (MAD)</option>
          <option value="41.2974,2.0833">Barcelona (BCN)</option>
          <option value="25.2532,55.3657">Dubai (DXB)</option>
          <option value="40.6413,-73.7781">New York (JFK)</option>
          <option value="33.9416,-118.4085">Los Angeles (LAX)</option>
          <option value="37.6213,-122.3790">San Francisco (SFO)</option>
          <option value="41.9742,-87.9073">Chicago O'Hare (ORD)</option>
          <option value="33.6407,-84.4277">Atlanta (ATL)</option>
          <option value="43.6777,-79.6248">Toronto Pearson (YYZ)</option>
          <option value="1.3644,103.9915">Singapore Changi (SIN)</option>
          <option value="35.5494,139.7798">Tokyo Haneda (HND)</option>
          <option value="-33.9399,151.1753">Sydney (SYD)</option>
        </select>
      </div>
      <div class="grid-3">
        <div class="field">
          <label>Latitude</label>
          <input type="number" name="latitude" id="f-lat" step="0.000001" min="-90" max="90" required>
        </div>
        <div class="field">
          <label>Longitude</label>
          <input type="number" name="longitude" id="f-lon" step="0.000001" min="-180" max="180" required>
        </div>
        <div class="field">
          <label>Radar Range (<span id="f-rad-unit">mi</span>)</label>
          <input type="number" id="f-rad-dist" step="5" min="5" max="350" value="69" required>
          <input type="hidden" name="radius" id="f-rad" value="1.0">
        </div>
      </div>
    </div>

    <div class="card">
      <div class="card-title"><span>2. Gift Personalization & Night Schedule</span></div>
      <div class="grid-2">
        <div class="field">
          <label>Frame Header Title</label>
          <input type="text" name="gift-title" id="f-title" maxlength="32" placeholder="e.g. ALEX'S SKY FRAME">
        </div>
        <div class="field">
          <label>Gift Greeting / Welcome Subtitle</label>
          <input type="text" name="gift-subtitle" id="f-subtitle" maxlength="48" placeholder="e.g. Made with love for you ✈">
        </div>
      </div>
      <div class="grid-3">
        <div class="field">
          <label>Timezone Offset (mins from UTC)</label>
          <div class="row-input">
            <input type="number" name="tz-offset" id="f-tz" step="15" min="-720" max="840" placeholder="0">
            <button type="button" class="btn btn-secondary" style="padding:10px 10px;font-size:0.78rem" onclick="usePhoneTz()">Phone TZ</button>
          </div>
        </div>
        <div class="field">
          <label>Daytime Brightness (<span id="v-bright">80</span>%)</label>
          <input type="range" name="brightness" id="f-bright" min="5" max="100" step="5" value="80" oninput="document.getElementById('v-bright').textContent=this.value">
        </div>
        <div class="field">
          <label>Night Brightness (<span id="v-nbright">10</span>%, 0 = screen off)</label>
          <input type="range" name="night-brightness" id="f-nbright" min="0" max="100" step="5" value="10" oninput="document.getElementById('v-nbright').textContent=this.value">
        </div>
        <div class="field">
          <label>Night Quiet Start Hour (0-23)</label>
          <input type="number" name="night-start" id="f-nstart" min="0" max="23" value="23">
        </div>
        <div class="field">
          <label>Night Quiet End Hour (0-23)</label>
          <input type="number" name="night-end" id="f-nend" min="0" max="23" value="7">
        </div>
        <div class="field">
          <label>Clock Format</label>
          <select name="clock-24h" id="f-clock24">
            <option value="true">24-hour (14:15)</option>
            <option value="false">12-hour (2:15 PM)</option>
          </select>
        </div>
      </div>
      <div class="check-grid">
        <label class="check-item"><input type="checkbox" name="night-dim" id="f-ndim"> Dim display at night (uses night brightness)</label>
        <label class="check-item"><input type="checkbox" name="auto-cycle-views" id="f-autocycle"> Auto-cycle display views</label>
      </div>
    </div>

    <div class="card">
      <div class="card-title"><span>3. Display & Media Preferences</span></div>
      <div class="grid-3" style="margin-bottom:12px">
        <div class="field">
          <label>Default View</label>
          <select name="view-mode" id="f-view">
            <option value="radar">Radar + Spotter Card</option>
            <option value="board">Departure Board</option>
            <option value="poster">Portrait Poster</option>
            <option value="ticket">Boarding Pass</option>
            <option value="clock">Ambient Clock</option>
          </select>
        </div>
        <div class="field">
          <label>Color Theme</label>
          <select name="theme" id="f-theme">
            <option value="cockpit">Midnight Cockpit</option>
            <option value="gallery">AvioFrame Gallery Light</option>
            <option value="solari">Split-Flap Amber</option>
            <option value="blueprint">Technical Blueprint</option>
            <option value="radar">Classic Radar Green</option>
          </select>
        </div>
        <div class="field">
          <label>Units</label>
          <select name="units" id="f-units">
            <option value="imperial">Imperial (kt, ft, mi)</option>
            <option value="metric">Metric (m/s, m, km)</option>
          </select>
        </div>
      </div>
      <div class="check-grid">
        <label class="check-item"><input type="checkbox" name="media" id="f-media"> Live Plane Photos & Carrier Logos</label>
        <label class="check-item"><input type="checkbox" name="scanline" id="f-scan"> Radar Sweep Line</label>
        <label class="check-item"><input type="checkbox" name="infotext" id="f-info"> Radar Aircraft Labels</label>
        <label class="check-item"><input type="checkbox" name="triangle" id="f-tri"> Directional Plane Vectors</label>
        <label class="check-item"><input type="checkbox" name="altitude-color" id="f-altcol"> Color-Code Radar by Altitude</label>
      </div>
    </div>

    <details class="card adv-card">
      <summary>4. Advanced: Optional API Keys (Not Required)</summary>
      <p style="font-size:0.8rem;color:var(--muted);margin:10px 0">
        Not required — live flight tracking, routes, aircraft photos, and airline logos all work out of the box with no API keys.
      </p>
      <div class="field">
        <label>Primary ADS-B Tracking Provider</label>
        <select name="tracking-provider" id="f-provider">
          <option value="adsblol">Keyless Auto (adsb.lol + adsb.fi + airplanes.live)</option>
          <option value="opensky">OpenSky Network</option>
        </select>
      </div>
      <div class="grid-3">
        <div class="field">
          <label>OpenSky Client ID (Optional)</label>
          <input type="text" name="opensky-id" id="f-osid">
        </div>
        <div class="field">
          <label>OpenSky Client Secret (Optional)</label>
          <input type="password" name="opensky-secret" id="f-ossec">
        </div>
        <div class="field">
          <label>AirLabs API Key (Optional)</label>
          <input type="text" name="airlabs-key" id="f-airlabs">
        </div>
      </div>
    </details>

    <button type="submit" class="btn" style="width:100%;padding:14px;font-size:1rem">Save & Apply Immediately</button>
  </form>
</div>

<div class="toast" id="toast">Updated!</div>

<script>
let currentUnits = 'imperial';
let currentSleeping = false;
let autoSwitchedToSetup = false;

function esc(s) {
  return String(s || '').replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;').replace(/"/g,'&quot;');
}

function degToDist(deg, units) {
  return deg * (units === 'metric' ? 111.32 : 69.17);
}

function distToDeg(dist, units) {
  return dist / (units === 'metric' ? 111.32 : 69.17);
}

function showToast(msg) {
  const t = document.getElementById('toast');
  t.textContent = msg;
  t.style.display = 'block';
  setTimeout(() => { t.style.display = 'none'; }, 2400);
}

function switchTab(tab) {
  document.getElementById('tab-remote').classList.toggle('hidden', tab !== 'remote');
  document.getElementById('tab-setup').classList.toggle('hidden', tab !== 'setup');
  document.getElementById('tabBtnRemote').classList.toggle('active', tab === 'remote');
  document.getElementById('tabBtnSetup').classList.toggle('active', tab === 'setup');
}

function sendControl(params) {
  const fd = new FormData();
  for (const k in params) fd.append(k, params[k]);
  fetch('/api/control', { method: 'POST', body: fd })
    .then(r => r.json())
    .then(data => {
      updateStatusUI(data);
      showToast('Applied to display');
    })
    .catch(() => showToast('Connection error'));
}

function setRangeFromSlider(val) {
  const deg = distToDeg(parseFloat(val), currentUnits);
  sendControl({ radius: deg.toFixed(4) });
}

function toggleSleep() {
  sendControl({ sleep: currentSleeping ? '0' : '1' });
}

function captureSnap() {
  const url = '/screenshot.bmp?t=' + Date.now();
  const img = document.getElementById('snap-img');
  const dl = document.getElementById('snap-dl');
  img.onload = () => { img.classList.remove('hidden'); dl.classList.remove('hidden'); };
  img.src = url;
  dl.href = url;
}

function pinFlight() {
  const val = document.getElementById('pin-input').value.trim().toUpperCase();
  sendControl({ pin: val });
}

function clearPin() {
  document.getElementById('pin-input').value = '';
  sendControl({ pin: '' });
}

function usePhoneTz() {
  const off = -new Date().getTimezoneOffset();
  document.getElementById('f-tz').value = off;
  const sign = off >= 0 ? '+' : '';
  showToast('Timezone set: UTC' + sign + (off / 60));
}

function searchLocation() {
  const q = document.getElementById('city-search').value.trim();
  if (!q) return;
  const resEl = document.getElementById('geo-results');
  resEl.innerHTML = '<div style="color:var(--muted);font-size:0.82rem">Searching...</div>';
  resEl.classList.remove('hidden');
  fetch('https://geocoding-api.open-meteo.com/v1/search?name=' + encodeURIComponent(q) + '&count=5&language=en&format=json')
    .then(r => r.json())
    .then(data => {
      const list = data.results || [];
      if (list.length === 0) {
        resEl.innerHTML = '<div style="color:var(--muted);font-size:0.82rem">No matches found. Try a larger nearby town or pick an airport preset below.</div>';
        return;
      }
      resEl.innerHTML = list.map((item, idx) => {
        const sub = [item.admin1, item.country].filter(Boolean).join(', ');
        return `<div class="geo-item" data-lat="${item.latitude}" data-lon="${item.longitude}" onclick="pickGeo(this)">
          <span><b>${esc(item.name)}</b> <span style="color:var(--muted)">${esc(sub)}</span></span>
          <span style="color:var(--accent)">Select</span>
        </div>`;
      }).join('');
    })
    .catch(() => {
      resEl.innerHTML = '<div style="color:var(--muted);font-size:0.82rem">Search unavailable offline — pick an airport preset below or enter coordinates.</div>';
    });
}

function pickGeo(el) {
  document.getElementById('f-lat').value = parseFloat(el.dataset.lat).toFixed(5);
  document.getElementById('f-lon').value = parseFloat(el.dataset.lon).toFixed(5);
  document.getElementById('geo-results').classList.add('hidden');
  showToast('Location filled — tap Save below');
}

function applyCityPreset(val) {
  if (!val) return;
  const parts = val.split(',');
  if (parts.length === 2) {
    document.getElementById('f-lat').value = parts[0];
    document.getElementById('f-lon').value = parts[1];
    showToast('Coordinates filled — tap Save below');
  }
}

function usePhoneGps() {
  if (!navigator.geolocation) return;
  navigator.geolocation.getCurrentPosition(
    pos => {
      document.getElementById('f-lat').value = pos.coords.latitude.toFixed(5);
      document.getElementById('f-lon').value = pos.coords.longitude.toFixed(5);
      showToast('Phone GPS coordinates captured!');
    },
    () => { showToast('GPS unavailable — use Search or presets'); },
    { timeout: 6000 }
  );
}

if (window.isSecureContext && navigator.geolocation) {
  document.getElementById('gps-btn').classList.remove('hidden');
}

function updateStatusUI(s) {
  if (!s) return;
  if (s.giftTitle) document.getElementById('hdr-title').textContent = s.giftTitle;
  if (s.giftSubtitle) document.getElementById('hdr-sub').textContent = s.giftSubtitle;
  document.getElementById('hdr-count').textContent = (s.trackedCount || 0) + ' Airborne';

  ['radar','board','poster','ticket','clock'].forEach(v => {
    const el = document.getElementById('view-' + v);
    if (el) el.classList.toggle('active', s.view === v);
  });
  ['gallery','cockpit','solari','blueprint','radar'].forEach(t => {
    const el = document.getElementById('theme-' + t);
    if (el) el.classList.toggle('active', s.theme === t);
  });

  if (s.units) currentUnits = s.units;
  if (typeof s.radius === 'number') {
    const dist = Math.round(degToDist(s.radius, currentUnits));
    const unitLbl = s.distUnit || (currentUnits === 'metric' ? 'km' : 'mi');
    document.getElementById('rad-label').textContent = dist + ' ' + unitLbl;
    const sl = document.getElementById('rad-slider');
    sl.min = currentUnits === 'metric' ? 15 : 10;
    sl.max = currentUnits === 'metric' ? 320 : 200;
    sl.value = Math.max(sl.min, Math.min(sl.max, dist));
  }

  if (typeof s.brightness === 'number') {
    document.getElementById('br-label').textContent = s.brightness + '%';
    document.getElementById('br-slider').value = s.brightness;
  }
  currentSleeping = !!s.sleeping;
  document.getElementById('sleep-btn').textContent = currentSleeping ? 'Wake Screen' : 'Sleep Screen';

  const pinStatus = document.getElementById('pin-status');
  if (s.pinnedQuery) {
    pinStatus.textContent = s.pinTracked ? ('★ Tracking live: ' + s.pinnedQuery) : ('⏳ Waiting for ' + s.pinnedQuery + ' on radar…');
    if (document.activeElement !== document.getElementById('pin-input')) {
      document.getElementById('pin-input').value = s.pinnedQuery;
    }
  } else {
    pinStatus.textContent = '';
  }

  document.getElementById('st-active').textContent = s.trackedCount || 0;
  document.getElementById('st-total').textContent = s.totalSpotted || 0;
  if (s.closestDist && s.closestDist > 0) {
    document.getElementById('st-closest').textContent = s.closestDist.toFixed(1) + ' ' + (s.distUnit || 'km');
    document.getElementById('st-closest-call').textContent = 'Closest (' + (s.closestCallsign || '') + ')';
  }

  const listEl = document.getElementById('flight-list');
  if (!s.flights || s.flights.length === 0) {
    const msg = (s.locationConfigured === false)
      ? 'Set your home location in the <b>Setup &amp; Personalize</b> tab to start tracking.'
      : 'No airborne flights currently in range.';
    listEl.innerHTML = `<div style="color:var(--muted);font-size:0.85rem;text-align:center;padding:16px">${msg}</div>`;
  } else {
    listEl.innerHTML = s.flights.map(f => {
      const route = (f.dep || f.arr) ? ` · <b>${esc(f.dep || '---')} → ${esc(f.arr || '---')}</b>` : '';
      const pinBadge = f.pinned ? '<span class="badge badge-pin">PINNED</span>' : '';
      const cls = 'flight-item' + (f.selected ? ' selected' : '') + (f.pinned ? ' pinned' : '');
      return `<div class="${cls}" onclick="sendControl({select:'${esc(f.icao)}'})">
        <div>
          <div class="f-main">${esc(f.callsign)} <span class="badge">${esc(f.type)}</span>${pinBadge}</div>
          <div class="f-sub">${esc(f.airline)}${f.reg ? ' (' + esc(f.reg) + ')' : ''}${route}</div>
        </div>
        <div class="f-right">
          <div class="f-dist">${esc(f.dist)} ${esc(s.distUnit || 'mi')} ${esc(f.dir)}</div>
          <div class="f-sub">${esc(f.alt)} ${esc(s.altUnit || 'ft')} · ${esc(f.speed)} ${esc(s.speedUnit || 'kt')}</div>
        </div>
      </div>`;
    }).join('');
  }
}

function refreshStatus() {
  fetch('/api/status').then(r => r.json()).then(updateStatusUI).catch(() => {});
}

function loadConfig() {
  fetch('/api/config').then(r => r.json()).then(c => {
    document.getElementById('f-lat').value = c.latitude || '';
    document.getElementById('f-lon').value = c.longitude || '';
    const u = c.units || 'imperial';
    currentUnits = u;
    const radDeg = parseFloat(c.radius || '1.0');
    document.getElementById('f-rad').value = radDeg;
    document.getElementById('f-rad-unit').textContent = (u === 'metric') ? 'km' : 'mi';
    document.getElementById('f-rad-dist').value = Math.round(degToDist(radDeg, u));
    document.getElementById('f-title').value = c.giftTitle || 'SKY FRAME';
    document.getElementById('f-subtitle').value = c.giftSubtitle || 'Live Aviation Display';
    document.getElementById('f-tz').value = c.tzOffset || '0';
    document.getElementById('f-nstart').value = c.nightStart || '23';
    document.getElementById('f-nend').value = c.nightEnd || '7';
    document.getElementById('f-clock24').value = (c.clock24h === 'false') ? 'false' : 'true';
    {
      const b = (c.brightness !== undefined && c.brightness !== '') ? c.brightness : '80';
      const nb = (c.nightBrightness !== undefined && c.nightBrightness !== '') ? c.nightBrightness : '10';
      document.getElementById('f-bright').value = b;
      document.getElementById('v-bright').textContent = b;
      document.getElementById('f-nbright').value = nb;
      document.getElementById('v-nbright').textContent = nb;
    }
    document.getElementById('f-ndim').checked = c.nightDim !== false && c.nightDim !== 'false';
    document.getElementById('f-autocycle').checked = c.autoCycle === 'true';
    document.getElementById('f-view').value = c.viewMode || 'radar';
    document.getElementById('f-theme').value = c.theme || 'radar';
    document.getElementById('f-units').value = u;
    document.getElementById('f-media').checked = c.media !== 'false';
    document.getElementById('f-scan').checked = c.scanline !== 'false';
    document.getElementById('f-info').checked = c.infotext !== 'false';
    document.getElementById('f-tri').checked = c.triangle !== 'false';
    document.getElementById('f-altcol').checked = c.altitudeColor !== 'false';
    document.getElementById('f-provider').value = c.trackingProvider || 'adsblol';
    document.getElementById('f-osid').value = c.openskyId || '';
    document.getElementById('f-ossec').value = c.openskySecret || '';
    document.getElementById('f-airlabs').value = c.airlabsKey || '';
    if (!c.latitude && !c.longitude && !autoSwitchedToSetup) {
      autoSwitchedToSetup = true;
      document.getElementById('setup-welcome').classList.remove('hidden');
      switchTab('setup');
    }
  });
}

function saveConfig(e) {
  e.preventDefault();
  const u = document.getElementById('f-units').value || 'imperial';
  const distVal = parseFloat(document.getElementById('f-rad-dist').value || '69');
  document.getElementById('f-rad').value = distToDeg(distVal, u).toFixed(4);
  const fd = new FormData(document.getElementById('cfgForm'));
  fetch('/save', { method: 'POST', body: fd })
    .then(r => r.text())
    .then(msg => {
      document.getElementById('setup-welcome').classList.add('hidden');
      showToast(msg || 'Saved & applied!');
      refreshStatus();
    });
}

loadConfig();
refreshStatus();
setInterval(refreshStatus, 4000);
</script>
</body>
</html>
)RAWHTML";

void ConfigurationWebServer::Initialise() {
    if (!MDNS.begin("microradar")) {
        Serial.println("[WARN] Failed to start mDNS. Continuing without mDNS...");
    }

    // Serve self-contained mobile remote & setup app
    server.on("/", HTTP_GET, [](AsyncWebServerRequest* request) {
        request->send(200, "text/html", reinterpret_cast<const uint8_t*>(CONFIG_HTML), sizeof(CONFIG_HTML) - 1);
    });

    // Serve stored configuration JSON
    server.on("/api/config", HTTP_GET, [&](AsyncWebServerRequest* request) {
        prefs.begin("config", true);
        JsonDocument doc;
        doc["latitude"] = prefs.getString("latitude", "");
        doc["longitude"] = prefs.getString("longitude", "");
        doc["radius"] = prefs.getString("radius", "1.0");
        doc["giftTitle"] = prefs.getString("gift-title", "SKY FRAME");
        doc["giftSubtitle"] = prefs.getString("gift-subtitle", "Live Aviation Display");
        doc["tzOffset"] = prefs.getString("tz-offset", "0");
        doc["nightStart"] = prefs.getString("night-start", "23");
        doc["nightEnd"] = prefs.getString("night-end", "7");
        doc["clock24h"] = prefs.getString("clock-24h", "true");
        doc["brightness"] = prefs.getString("brightness", "80");
        doc["nightBrightness"] = prefs.getString("night-brightness", "10");
        doc["nightDim"] = prefs.getString("night-dim", "true") == "true";
        doc["autoCycle"] = prefs.getString("auto-cycle-views", "false");
        doc["viewMode"] = prefs.getString("view-mode", "radar");
        doc["theme"] = prefs.getString("theme", "radar");
        doc["units"] = prefs.getString("units", "imperial");
        doc["media"] = prefs.getString("media", "true");
        doc["scanline"] = prefs.getString("scanline", "true");
        doc["infotext"] = prefs.getString("infotext", "true");
        doc["triangle"] = prefs.getString("triangle", "true");
        doc["altitudeColor"] = prefs.getString("altitude-color", "true");
        doc["trackingProvider"] = prefs.getString("tracking-provider", "adsblol");
        doc["openskyId"] = prefs.getString("opensky-id", "");
        String secret = prefs.getString("opensky-secret", "");
        std::fill(secret.begin(), secret.end(), '*');
        doc["openskySecret"] = secret;
        doc["airlabsKey"] = prefs.getString("airlabs-key", "");
        prefs.end();

        String json;
        serializeJson(doc, json);
        request->send(200, "application/json", json);
    });

    // Serve live radar & flights status JSON
    server.on("/api/status", HTTP_GET, [&](AsyncWebServerRequest* request) {
        if (aircraftMgr) {
            request->send(200, "application/json", aircraftMgr->BuildStatusJson());
        } else {
            request->send(200, "application/json", "{}");
        }
    });

    // Stream live 800x480 framebuffer as 24-bit BMP for glare-free inspection
    server.on("/screenshot.bmp", HTTP_GET, [&](AsyncWebServerRequest* request) {
        if (!framebuffer || !framebuffer->getBuffer()) {
            request->send(503, "text/plain", "Framebuffer unavailable");
            return;
        }
        const int w = framebuffer->width();
        const int h = framebuffer->height();
        const uint32_t rowBytes = static_cast<uint32_t>(w) * 3u; // 800*3 = 2400 (already 4-byte aligned)
        const uint32_t imgBytes = rowBytes * static_cast<uint32_t>(h);
        const uint32_t fileBytes = 54u + imgBytes;

        struct BmpStreamState {
            uint16_t* snap;
            bool ownsSnap;
            int w;
            int h;
            uint32_t rowBytes;
            uint32_t pos;
            uint8_t header[54];
            ~BmpStreamState() { if (ownsSnap && snap) heap_caps_free(snap); }
        };

        // Request an atomic snapshot from the UI loop right after a complete frame is drawn
        uint16_t* snap = static_cast<uint16_t*>(heap_caps_malloc(static_cast<size_t>(w) * h * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        bool owns = false;
        if (snap) {
            screenshotBuf = snap;
            screenshotRequested = true;
            unsigned long t0 = millis();
            while (screenshotRequested && millis() - t0 < 350) {
                vTaskDelay(pdMS_TO_TICKS(5));
            }
            if (!screenshotRequested) {
                owns = true;
            } else {
                screenshotRequested = false;
                screenshotBuf = nullptr;
                heap_caps_free(snap);
                snap = nullptr;
            }
        }
        auto st = std::make_shared<BmpStreamState>();
        st->snap = owns ? snap : static_cast<uint16_t*>(framebuffer->getBuffer());
        st->ownsSnap = owns;
        st->w = w; st->h = h; st->rowBytes = rowBytes; st->pos = 0;
        memset(st->header, 0, sizeof(st->header));
        st->header[0] = 'B'; st->header[1] = 'M';
        memcpy(st->header + 2, &fileBytes, 4);
        uint32_t off = 54; memcpy(st->header + 10, &off, 4);
        uint32_t dib = 40; memcpy(st->header + 14, &dib, 4);
        int32_t bw = w, bh = h;
        memcpy(st->header + 18, &bw, 4);
        memcpy(st->header + 22, &bh, 4);
        uint16_t planes = 1, bpp = 24;
        memcpy(st->header + 26, &planes, 2);
        memcpy(st->header + 28, &bpp, 2);
        memcpy(st->header + 34, &imgBytes, 4);

        auto* resp = request->beginChunkedResponse("image/bmp", [st, fileBytes](uint8_t* buffer, size_t maxLen, size_t /*index*/) -> size_t {
            if (st->pos >= fileBytes) {
                return 0;
            }
            size_t written = 0;
            if (st->pos < 54) {
                size_t n = std::min(maxLen, static_cast<size_t>(54 - st->pos));
                memcpy(buffer, st->header + st->pos, n);
                st->pos += n;
                written += n;
            }
            while (written < maxLen && st->pos < fileBytes) {
                uint32_t imgOff = st->pos - 54;
                int bmpRow = static_cast<int>(imgOff / st->rowBytes);
                int srcY = st->h - 1 - bmpRow;
                int xByte = static_cast<int>(imgOff % st->rowBytes);
                if (xByte == 0 && (maxLen - written) >= st->rowBytes) {
                    const uint16_t* rowPtr = st->snap + srcY * st->w;
                    uint8_t* dst = buffer + written;
                    for (int x = 0; x < st->w; ++x) {
                        uint16_t p = __builtin_bswap16(rowPtr[x]);
                        *dst++ = static_cast<uint8_t>((p & 0x1F) * 255 / 31);
                        *dst++ = static_cast<uint8_t>(((p >> 5) & 0x3F) * 255 / 63);
                        *dst++ = static_cast<uint8_t>(((p >> 11) & 0x1F) * 255 / 31);
                    }
                    st->pos += st->rowBytes;
                    written += st->rowBytes;
                } else {
                    int x = xByte / 3;
                    int c = xByte % 3;
                    uint16_t p = __builtin_bswap16(st->snap[srcY * st->w + x]);
                    uint8_t val = (c == 0) ? static_cast<uint8_t>((p & 0x1F) * 255 / 31)
                                : (c == 1) ? static_cast<uint8_t>(((p >> 5) & 0x3F) * 255 / 63)
                                           : static_cast<uint8_t>(((p >> 11) & 0x1F) * 255 / 31);
                    buffer[written++] = val;
                    st->pos++;
                }
            }
            return written;
        });
        request->send(resp);
    });

    // Instant live remote control endpoint (no reboot required)
    server.on("/api/control", HTTP_POST, [&](AsyncWebServerRequest* request) {
        if (aircraftMgr) {
            if (request->hasParam("view", true)) {
                String v = request->getParam("view", true)->value();
                aircraftMgr->SetViewMode(ParseViewMode(v), true);
            }
            if (request->hasParam("theme", true)) {
                String t = request->getParam("theme", true)->value();
                aircraftMgr->SetThemeId(ParseThemeId(t), true);
            }
            if (request->hasParam("radius", true)) {
                double r = request->getParam("radius", true)->value().toDouble();
                if (r > 0.0) aircraftMgr->setRadius(r);
            }
            if (request->hasParam("radiusDelta", true)) {
                double d = request->getParam("radiusDelta", true)->value().toDouble();
                aircraftMgr->adjustRadius(d);
            }
            if (request->hasParam("pin", true)) {
                String p = request->getParam("pin", true)->value();
                aircraftMgr->SetPinnedFlightQuery(p, true);
            }
            if (request->hasParam("select", true)) {
                String icao = request->getParam("select", true)->value();
                if (!icao.isEmpty()) aircraftMgr->SelectFlight(icao);
            }
            if (request->hasParam("toggleStats", true)) {
                aircraftMgr->ToggleStatsModal();
            }
            if (request->hasParam("brightness", true)) {
                int pct = request->getParam("brightness", true)->value().toInt();
                aircraftMgr->SetBrightness(pct, true);
            }
            if (request->hasParam("sleep", true)) {
                String s = request->getParam("sleep", true)->value();
                aircraftMgr->SetDisplaySleep(s == "1" || s == "true");
            }
            request->send(200, "application/json", aircraftMgr->BuildStatusJson());
        } else {
            request->send(200, "application/json", "{}");
        }
    });

    // Handle configuration save without requiring a slow reboot
    server.on("/save", HTTP_POST, [&](AsyncWebServerRequest* request) {
        Serial.println("[POST] Saving configuration...");

        auto TrySaveParam = [request, this](const char* paramName) {
            const auto* param = request->getParam(paramName, true);
            if (param == nullptr) return false;
            prefs.putString(paramName, param->value());
            return true;
        };

        prefs.begin("config", false);

        TrySaveParam("latitude");
        TrySaveParam("longitude");
        TrySaveParam("radius");
        TrySaveParam("gift-title");
        TrySaveParam("gift-subtitle");
        TrySaveParam("tz-offset");
        TrySaveParam("night-start");
        TrySaveParam("night-end");
        TrySaveParam("clock-24h");
        TrySaveParam("brightness");
        TrySaveParam("night-brightness");
        TrySaveParam("view-mode");
        TrySaveParam("theme");
        TrySaveParam("units");
        TrySaveParam("tracking-provider");
        TrySaveParam("opensky-id");
        TrySaveParam("airlabs-key");

        const auto* secretParam = request->getParam("opensky-secret", true);
        if (secretParam != nullptr) {
            const String& secret = secretParam->value();
            if (secret.indexOf('*') == -1) {
                prefs.putString("opensky-secret", secret);
            }
        }

        prefs.putString("night-dim", request->hasParam("night-dim", true) ? "true" : "false");
        prefs.putString("auto-cycle-views", request->hasParam("auto-cycle-views", true) ? "true" : "false");
        prefs.putString("media", request->hasParam("media", true) ? "true" : "false");
        prefs.putString("scanline", request->hasParam("scanline", true) ? "true" : "false");
        prefs.putString("triangle", request->hasParam("triangle", true) ? "true" : "false");
        prefs.putString("altitude-color", request->hasParam("altitude-color", true) ? "true" : "false");
        prefs.putString("infotext", request->hasParam("infotext", true) ? "true" : "false");

        prefs.end();

        if (aircraftMgr) {
            aircraftMgr->ReloadRuntimeSettings();
        }

        request->send(200, "text/plain", "Settings saved & applied live!");
    });

    server.begin();
}

void ConfigurationWebServer::ServiceScreenshot()
{
    if (!screenshotRequested || !screenshotBuf || !framebuffer || !framebuffer->getBuffer()) return;
    size_t bytes = static_cast<size_t>(framebuffer->width()) * framebuffer->height() * sizeof(uint16_t);
    memcpy(screenshotBuf, framebuffer->getBuffer(), bytes);
    screenshotBuf = nullptr;
    screenshotRequested = false;
}

const String ConfigurationWebServer::GetStoredString(const char* key)
{
    prefs.begin("config", true);
    const String value = prefs.getString(key, "");
    prefs.end();
    return value;
}

void ConfigurationWebServer::SetStoredString(const char* key, String value)
{
    prefs.begin("config", false);
    prefs.putString(key, value);
    prefs.end();
}
