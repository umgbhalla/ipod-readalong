// Local origin: contact centre on the left edge. Mirror x for the right.
function edge(depth,span,flat,progress=1){
 const d=depth*Math.max(0,Math.min(1,progress)), h=span/2, a=Math.min(h,Math.max(0,flat/2)), k=(h-a)/3;
 return 'M0 '+(-h)+' C0 '+(-h+k)+' '+d+' '+(-a-k)+' '+d+' '+(-a)+' V'+a+' C'+d+' '+(a+k)+' 0 '+(h-k)+' 0 '+h+' Z';
}
