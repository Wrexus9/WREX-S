// Dormant E4/E6 contract simulator. No transport, database, authorization or production writes.
// The real WREX-C and WREX implementations remain authoritative.
const featureNames = ["status","transfer","start","pause","resume","cancel","camera","multitool","reconcile"];
const profiles = {
  moonraker: { model: "K1 Max", candidates: ["status","transfer","start","pause","resume","cancel"], unverified: ["camera","reconcile"] },
  flashforge: { model: "Creator 5 Pro", candidates: ["status","transfer","start","pause","resume","cancel","camera","multitool","reconcile"], unverified: [] }
};
const fail = code => { throw new Error(code); };
const validId = value => typeof value === "string" && /^[a-zA-Z0-9_-]{1,80}$/.test(value);
const mass = x => Number.isSafeInteger(x) && x >= 0;
const copy = x => JSON.parse(JSON.stringify(x));
const exact = (a,b) => JSON.stringify(a) === JSON.stringify(b);

// Detection is descriptive. Neither the advertised model nor a reachable endpoint grants a command.
function capabilityReport({provider, model, identity, firmware, adapter, observed, verification = {}}) {
  const p = Object.hasOwn(profiles, provider) ? profiles[provider] : null;
  const matched = !!p && model === p.model && validId(identity) && validId(adapter) &&
      typeof firmware === "string" && firmware.length > 0;
  return {
    matched, features: Object.fromEntries(featureNames.map(feature => {
      const candidate = matched && p.candidates.includes(feature);
      const record = Object.hasOwn(verification,feature) ? verification[feature] : null;
      const verified = candidate && record?.passed === true && record.identity === identity &&
        record.firmware === firmware && record.adapter === adapter && record.feature === feature;
      return [feature, {
        evidence: verified ? "verified" : candidate ? "candidate" : "unverified",
        // This candidate enables only supervised status observation. No writes, even if verified.
        pilotAvailable: feature === "status" && verified && observed === true
      }];
    }))
  };
}

// Pure ownership model. OS lock and durable journal MUST be implemented outside this reference.
function ownerState(physicalId) {
  if (!validId(physicalId)) fail("invalid_identity");
  return {physicalId, owner:null, generation:0, pending:null, recovery:false};
}
function ownership(state, event) {
  const s = copy(state);
  if (event.physicalId !== s.physicalId) fail("identity_mismatch");
  if (event.op === "claim") {
    if (!validId(event.session) || event.identityVerified !== true || event.osLockHeld !== true ||
        event.handoffConfirmed !== true || s.owner !== null || s.pending || s.recovery)
      fail("claim_blocked");
    s.owner = event.session; s.generation++; return s;
  }
  if (event.op === "recover") {
    if (s.owner !== null || event.osLockHeld !== true || event.identityVerified !== true ||
        event.reviewedPhysicalState !== true || !s.recovery) fail("recovery_blocked");
    if (s.pending && event.resolvedOperationId !== s.pending) fail("unresolved_operation");
    // Actual recovery must use existing WREX uncertain-operation resolution, never assert success here.
    s.pending = null; s.recovery = false; return s;
  }
  if (s.owner === null || event.session !== s.owner || event.generation !== s.generation)
    fail("stale_owner");
  if (event.op === "record_pending") {
    if (s.pending || !validId(event.operationId)) fail("pending_operation");
    s.pending = event.operationId;
  } else if (event.op === "record_resolved") {
    if (!s.pending || event.operationId !== s.pending || event.reviewedPhysicalState !== true) fail("unresolved_operation");
    s.pending = null;
  } else if (event.op === "release") {
    if (s.pending || event.drained !== true || event.activePrintResolved !== true) fail("unsafe_release");
    s.owner = null;
  } else if (event.op === "lost") {
    // Process/connection loss does not prove successful completion or safe handoff.
    s.owner = null; s.recovery = true;
  } else fail("unknown_operation");
  return s;
}

// Local-only personal farm attempt model, using integer milligrams and immutable spool bindings.
// This is a transaction test oracle, not a new stock ledger. No persistence or automatic completion.
function localFarm(spools) {
  if (!Array.isArray(spools) || spools.some(x => !validId(x.id)||!mass(x.remainingMg)) ||
      new Set(spools.map(x=>x.id)).size !== spools.length) fail("invalid_stock");
  return {authority:"local", spools:copy(spools), attempts:[], ledger:[]};
}
function beginAttempt(state,{id,plateId,sliceHash,bindings,operatorConfirmed,authority}) {
  if(state.authority!=="local" || authority!=="local") fail("wrong_authority");
  if (!validId(id)||!validId(plateId)||typeof sliceHash!=="string"||!(/^[a-f0-9]{64}$/).test(sliceHash)||
      operatorConfirmed!==true || !Array.isArray(bindings)||bindings.length===0||bindings.length>16)
    fail("invalid_attempt");
  if (state.attempts.some(a=>a.id===id || (a.plateId===plateId && ["active","needs_inspection"].includes(a.status))))
    fail("duplicate_attempt");
  const slots=new Set();
  for (const b of bindings) {
    if(!Number.isInteger(b.tool)||b.tool<0||b.tool>=16||slots.has(b.tool)||!mass(b.estimatedMg)||
        !state.spools.some(x=>x.id===b.spoolId)) fail("invalid_binding");
    slots.add(b.tool);
  }
  const s=copy(state);
  s.attempts.push({id,plateId,sliceHash,bindings:copy(bindings),status:"active",terminal:null});
  return s;
}
function reconcile(state,{attemptId,outcome,usage,operatorConfirmed,authority}) {
  if(state.authority!=="local"||authority!=="local")fail("wrong_authority");
  const original=state.attempts.find(a=>a.id===attemptId);
  if(!original||operatorConfirmed!==true||!["finished","failed","cancelled"].includes(outcome)||
      !Array.isArray(usage)||usage.length!==original.bindings.length)fail("invalid_reconciliation");
  const normalized=original.bindings.map(b=>{
    const u=usage.filter(x=>x.tool===b.tool);
    if(u.length!==1||!["actual","estimate"].includes(u[0].basis)||!mass(u[0].mg)||
      (u[0].basis==="estimate"&&(outcome!=="finished"||u[0].mg!==b.estimatedMg)))fail("invalid_usage");
    return {tool:b.tool,spoolId:b.spoolId,mg:u[0].mg,basis:u[0].basis};
  });
  const terminal={outcome,usage:normalized};
  if(original.terminal){
    if(!exact(original.terminal,terminal))fail("conflicting_replay");
    return copy(state);
  }
  if(original.status!=="active")fail("invalid_state");
  const s=copy(state),a=s.attempts.find(x=>x.id===attemptId);
  const debits=new Map();
  for(const u of normalized){const n=(debits.get(u.spoolId)||0)+u.mg;if(!mass(n))fail("mass_overflow");debits.set(u.spoolId,n);}
  for(const [id,mg] of debits){if(s.spools.find(x=>x.id===id).remainingMg<mg)fail("stock_review_required");}
  for(const [id,mg] of debits){s.spools.find(x=>x.id===id).remainingMg-=mg;}
  for(const u of normalized)s.ledger.push({attemptId,...u});
  a.terminal=terminal;a.status="needs_inspection";
  return s;
}
function inspect(state,{attemptId,decision,operatorConfirmed}) {
  const s=copy(state),a=s.attempts.find(x=>x.id===attemptId);
  if(!a||operatorConfirmed!==true||!["accepted","rejected"].includes(decision)||
      (a.status!=="needs_inspection"&&a.status!==decision))fail("invalid_inspection");
  a.status=decision;
  return s;
}

export {capabilityReport,ownerState,ownership,localFarm,beginAttempt,reconcile,inspect};
