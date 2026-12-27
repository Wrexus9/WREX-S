// Test-only normalized observation reducer; not a WREX-C wire parser or transport.
// Time and fault injection are explicit. No device calls, retries, writes or inventory.
const fail = code => { throw Error(code); };
const require = (condition, code) => { if (!condition) fail(code); };
const id = value => typeof value === "string" && /^[A-Za-z0-9_-]{1,80}$/.test(value);
const clock = value => Number.isSafeInteger(value) && value >= 0;
const states = new Set(["idle","printing","paused","finished","unknown"]);

export function monitorState() {
  return {generation:0, session:null, nextId:1, request:null, reading:null,
    online:false, lastNow:0, fault:null, reviewRequired:false, knownActive:false};
}

function offline(state, code, now) {
  return {...state, session:null, request:null, reading:null, online:false,
    fault:code, lastNow:now, reviewRequired:state.reviewRequired || state.knownActive};
}

export function observe(state, event) {
  // A reply/event from a retired process can never mutate a newer connection.
  if (["reply","lost","malformed","identity_changed"].includes(event.op) &&
      (state.session === null || event.generation !== state.generation ||
       event.session !== state.session)) return state;
  require(clock(event.now) && event.now >= state.lastNow, "invalid_clock");
  const now = event.now;
  if (event.op === "connect") {
    require(state.session === null && event.confirmed === true && id(event.session) &&
      typeof event.activeAttempt === "boolean", "explicit_handoff_required");
    require(state.generation < Number.MAX_SAFE_INTEGER, "generation_exhausted");
    return {...state, generation:state.generation+1, session:event.session, nextId:1,
      lastNow:now, request:null, reading:null, fault:null, online:false,
      knownActive:event.activeAttempt};
  }
  if (event.op === "poll") {
    require(state.session !== null && state.request === null, "poll_unavailable");
    require(clock(event.timeoutMs) && event.timeoutMs>0 && event.timeoutMs<=120000 &&
      Number.isSafeInteger(now+event.timeoutMs) && state.nextId<=2147483647, "invalid_deadline");
    return {...state, lastNow:now, nextId:state.nextId+1,
      request:{id:state.nextId, deadline:now+event.timeoutMs}};
  }
  if (event.op === "tick") {
    if(state.request && now >= state.request.deadline) return offline(state,"deadline",now);
    return {...state,lastNow:now};
  }
  if (event.op === "lost" || event.op === "malformed" || event.op === "identity_changed") {
    return offline(state,event.op,now);
  }
  require(event.op === "reply", "unknown_event");
  if(!state.request || event.id !== state.request.id || event.version !== 1)
    return offline(state,"uncorrelated_reply",now);
  if(now >= state.request.deadline) return offline(state,"deadline",now);
  if(event.ok !== true) return offline(state,"read_failed",now);
  const value=event.snapshot;
  // This is deliberately a normalized synthetic projection, not the actual provider schema.
  if(!value || !states.has(value.state) || typeof value.progress !== "number" ||
     !Number.isFinite(value.progress) || value.progress<0 || value.progress>100)
    return offline(state,"invalid_snapshot",now);
  // "finished" or "idle" is observation only, never completion evidence or a stock event.
  return {...state, request:null, online:true, reading:{state:value.state,progress:value.progress},
    knownActive:state.knownActive || ["printing","paused"].includes(value.state), lastNow:now};
}
