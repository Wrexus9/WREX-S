import assert from "node:assert/strict";
import {test} from "node:test";
import {registry,registerBinding,openObservation,disconnect,recordObservation,report,verifyFeature}
  from "./firmware-registry-reference.mjs";

const c5={physicalId:"c5",provider:"flashforge",model:"Creator 5 Pro",identityConfirmed:true};
const k1={physicalId:"k1",provider:"moonraker",model:"K1 Max",identityConfirmed:true};
const read=(r,id="c5",now=11)=>report(r,id,{now,maxAgeMs:100});
const bind=(r=registry(),p=c5)=>registerBinding(r,p);
const open=(r,id="c5",extra={})=>openObservation(r,id,{session:"child-A",confirmed:true,now:1,...extra});
function obs(r,extra={},id="c5"){
  const p=r.printers.find(x=>x.id===id);
  return recordObservation(r,id,{provider:p.provider,model:p.model,bindingMatched:true,
    firmware:id==="c5"?"2.0.2":"1.0.0.25.20251015S",adapter:"bridge-v1",
    slotMap:id==="c5"?"map-four":"single",generation:p.generation,session:p.session,now:10,...extra});
}
const base=()=>obs(open(bind()));
function verify(r,feature="status",extra={},id="c5"){
  const p=r.printers.find(x=>x.id===id);
  return verifyFeature(r,id,{feature,evidenceId:id+"-"+feature+"-"+p.evidence.length,
    operatorReviewed:true,passed:true,scope:read(r,id,p.observedAt+1).features[feature].scope,
    now:p.observedAt+1,maxAgeMs:100,session:p.session,generation:p.generation,...extra});
}
test("model name alone cannot establish physical binding",()=>{
  assert.throws(()=>bind(registry(),{...c5,identityConfirmed:false}),/binding_review_required/);
  assert.throws(()=>bind(registry(),{...c5,provider:"moonraker"}),/binding_review_required/);
});
test("connection alone does not verify advertised capabilities",()=>{
  const r=base();assert.equal(read(r).features.status.evidence,"candidate");
  assert.equal(read(r).features.status.pilotAvailable,false);
});
test("only verified and freshly observed status is eligible",()=>{
  const r=verify(base());assert.equal(read(r).features.status.pilotAvailable,true);
  assert.equal(read(r,"c5",111).features.status.pilotAvailable,false);
  assert.equal(read(r,"c5",111).features.status.evidence,"verified");
});
test("firmware update invalidates current evidence but preserves history",()=>{
  const r=verify(verify(base(),"camera")), updated=obs(r,{firmware:"2.0.3",now:12});
  for(const f of ["status","camera"])assert.equal(read(updated,"c5",12).features[f].evidence,"candidate");
  assert.equal(updated.printers[0].evidence.length,2);
});
test("firmware rollback requires fresh review, not old historical pass",()=>{
  let r=verify(base());r=obs(r,{firmware:"2.0.3",now:12});r=obs(r,{firmware:"2.0.2",now:13});
  assert.equal(read(r,"c5",13).features.status.evidence,"candidate");
  assert.equal(read(verify(r),"c5",14).features.status.evidence,"verified");
});
test("exact firmware string includes build suffix, never assumes compatibility by major version",()=>{
  const r=obs(verify(base()),{firmware:"2.0.2-build2",now:12});
  assert.equal(read(r,"c5",12).features.status.evidence,"candidate");
});
test("unknown firmware blocks current evidence and returning version requires review",()=>{
  let r=obs(verify(base()),{firmware:"unknown",now:12});
  assert.equal(read(r,"c5",12).features.status.evidence,"unknown_context");
  assert.throws(()=>verify(r),/verification_review_required/);
  r=obs(r,{now:13});assert.equal(read(r,"c5",13).features.status.evidence,"candidate");
});
test("adapter update invalidates scoped verification",()=>{
  const r=obs(verify(base()),{adapter:"bridge-v2",now:12});
  assert.equal(read(r,"c5",12).features.status.evidence,"candidate");
});
test("slot-map change invalidates only slot-scoped capabilities",()=>{
  let r=base();for(const f of ["status","camera","transfer","start","multitool","reconcile","pause"])r=verify(r,f);
  r=obs(r,{slotMap:"map-changed",now:12});const p=read(r,"c5",12).features;
  for(const f of ["transfer","start","multitool","reconcile"])assert.equal(p[f].evidence,"candidate");
  for(const f of ["status","camera","pause"])assert.equal(p[f].evidence,"verified");
});
test("unknown mapping does not make status or camera depend on slot configuration",()=>{
  let r=verify(verify(base(),"camera"));r=obs(r,{slotMap:null,now:12});const p=read(r,"c5",12).features;
  assert.equal(p.camera.evidence,"verified");assert.equal(p.status.evidence,"verified");
  assert.equal(p.multitool.evidence,"unknown_context");
});
test("firmware change affects only selected physical printer",()=>{
  let r=verify(base());r=bind(r,k1);r=open(r,"k1");r=obs(r,{},"k1");r=verify(r,"status",{},"k1");
  r=obs(r,{firmware:"2.0.3",now:12});assert.equal(read(r,"k1",12).features.status.pilotAvailable,true);
  assert.equal(read(r,"c5",12).features.status.pilotAvailable,false);
});
test("K1 Max camera and dedicated multitool remain unverified",()=>{
  let r=bind(registry(),k1);r=obs(open(r,"k1"),{},"k1");
  for(const f of ["camera","multitool"])assert.equal(read(r,"k1").features[f].evidence,"unverified");
  assert.throws(()=>verify(r,"camera",{},"k1"),/verification_review_required/);
});
test("later failed verification supersedes prior pass for same scope",()=>{
  const r=verify(verify(base()),"status",{passed:false});
  assert.equal(read(r).features.status.evidence,"failed");assert.equal(read(r).features.status.pilotAvailable,false);
});
test("scope captured before update cannot be recorded as new firmware evidence",()=>{
  const old=base(),scope=read(old).features.status.scope,r=obs(old,{firmware:"2.0.3",now:12});
  assert.throws(()=>verify(r,"status",{scope}),/verification_review_required/);
});
test("record requires explicit operator review and unique evidence identifier",()=>{
  assert.throws(()=>verify(base(),"status",{operatorReviewed:false}),/verification_review_required/);
  const r=verify(base());
  assert.throws(()=>verify(r,"status",{evidenceId:r.printers[0].evidence[0].id}),/verification_review_required/);
});
test("disconnection clears eligibility until fresh explicit handoff and observation",()=>{
  let r=verify(base());r=disconnect(r,"c5",{session:"child-A",generation:1,now:12});
  assert.equal(read(r,"c5",12).features.status.pilotAvailable,false);
  assert.throws(()=>open(r,"c5",{now:13,confirmed:false}),/handoff_required/);
  r=open(r,"c5",{now:13,session:"child-B"});
  assert.equal(read(r,"c5",13).features.status.pilotAvailable,false);
  r=obs(r,{now:14});assert.equal(read(r,"c5",14).features.status.pilotAvailable,true);
});
test("retired session cannot overwrite current firmware evidence",()=>{
  let r=verify(base());r=disconnect(r,"c5",{session:"child-A",generation:1,now:12});
  r=obs(open(r,"c5",{session:"child-B",now:13}),{now:14});
  assert.strictEqual(obs(r,{session:"child-A",generation:1,firmware:"2.0.3",now:15}),r);
});
test("ambiguous physical identity clears evidence and requires a new handoff",()=>{
  const r=obs(verify(base()),{bindingMatched:false,now:12});
  assert.equal(read(r,"c5",12).features.status.pilotAvailable,false);
  assert.equal(r.printers[0].session,null);
  const fresh=obs(open(r,"c5",{session:"child-B",now:13}),{now:14});
  assert.equal(read(fresh,"c5",14).features.status.evidence,"candidate");
});
test("even fully verified write capability does not authorize a printer command",()=>{
  let r=base();
  for(const f of ["transfer","start","pause","resume","cancel","camera","multitool","reconcile"])r=verify(r,f);
  for(const f of ["transfer","start","pause","resume","cancel","camera","multitool","reconcile"]){
    assert.equal(read(r).features[f].evidence,"verified");assert.equal(read(r).features[f].pilotAvailable,false);
  }
});
