# MAPF Tracker Automated Warehouse Gap Table (Stage 1)

- Snapshot UTC: `2026-12-02T21:32:41Z`
- Source API: `https://fe2410d1.pathfinding.ai/api/instance/download/map/<id>` (`tracker.pathfinding.ai`)
- Host Ownership Split: MacBook (`warehouse-20-40-10-2-1`, `warehouse-20-40-10-2-2`); Mac Studio (`warehouse-10-20-10-2-1`, `warehouse-10-20-10-2-2`).

## Per-Map Summary

- **`warehouse-20-40-10-2-1`** (macbook): `47730` instances, `13472` closed, **`34258` open (71.77%)**, `17812` monotonicity spikes, max gap **`121455`** (`random-4 k=1000`).

### Top 10 Open Targets — `warehouse-20-40-10-2-1` (macbook, <=2/scen)
1. `random-4` `k=1000`: LB=`166711`, BKS=`288166`, gap=`121455` (`72.854%`), mono_excess=`0`
2. `random-5` `k=990`: LB=`161579`, BKS=`279548`, gap=`117969` (`73.01%`), mono_excess=`1868`
3. `random-11` `k=991`: LB=`162659`, BKS=`280184`, gap=`117525` (`72.252%`), mono_excess=`75033`
4. `random-5` `k=991`: LB=`161728`, BKS=`277680`, gap=`115952` (`71.696%`), mono_excess=`0`
5. `random-11` `k=985`: LB=`161644`, BKS=`276606`, gap=`114962` (`71.12%`), mono_excess=`71455`
6. `even-18` `k=899`: LB=`173899`, BKS=`288610`, gap=`114711` (`65.964%`), mono_excess=`70370`
7. `even-19` `k=898`: LB=`174199`, BKS=`286839`, gap=`112640` (`64.662%`), mono_excess=`74209`
8. `random-4` `k=931`: LB=`155164`, BKS=`266757`, gap=`111593` (`71.919%`), mono_excess=`79711`
9. `even-5` `k=864`: LB=`161476`, BKS=`261975`, gap=`100499` (`62.238%`), mono_excess=`64121`
10. `random-16` `k=846`: LB=`139734`, BKS=`233048`, gap=`93314` (`66.78%`), mono_excess=`64655`
- **`warehouse-20-40-10-2-2`** (macbook): `49990` instances, `22597` closed, **`27393` open (54.8%)**, `9180` monotonicity spikes, max gap **`51717`** (`even-5 k=1011`).

### Top 10 Open Targets — `warehouse-20-40-10-2-2` (macbook, <=2/scen)
1. `even-5` `k=1011`: LB=`232103`, BKS=`283820`, gap=`51717` (`22.282%`), mono_excess=`24135`
2. `even-5` `k=1036`: LB=`236919`, BKS=`284961`, gap=`48042` (`20.278%`), mono_excess=`17586`
3. `even-20` `k=972`: LB=`215707`, BKS=`263274`, gap=`47567` (`22.052%`), mono_excess=`21376`
4. `even-20` `k=958`: LB=`212272`, BKS=`255587`, gap=`43315` (`20.405%`), mono_excess=`19631`
5. `even-22` `k=1017`: LB=`227980`, BKS=`270574`, gap=`42594` (`18.683%`), mono_excess=`13085`
6. `even-23` `k=1010`: LB=`223396`, BKS=`264428`, gap=`41032` (`18.367%`), mono_excess=`0`
7. `even-18` `k=1012`: LB=`226162`, BKS=`265879`, gap=`39717` (`17.561%`), mono_excess=`13817`
8. `even-16` `k=971`: LB=`214416`, BKS=`253915`, gap=`39499` (`18.422%`), mono_excess=`17372`
9. `even-16` `k=1003`: LB=`222097`, BKS=`261479`, gap=`39382` (`17.732%`), mono_excess=`12288`
10. `even-22` `k=1018`: LB=`228039`, BKS=`267230`, gap=`39191` (`17.186%`), mono_excess=`9741`
- **`warehouse-10-20-10-2-1`** (studio): `32493` instances, `7439` closed, **`25054` open (77.11%)**, `11006` monotonicity spikes, max gap **`153708`** (`random-3 k=915`).

### Top 10 Open Targets — `warehouse-10-20-10-2-1` (studio, <=2/scen)
1. `random-3` `k=915`: LB=`74026`, BKS=`227734`, gap=`153708` (`207.641%`), mono_excess=`3504`
2. `random-19` `k=929`: LB=`73644`, BKS=`227308`, gap=`153664` (`208.658%`), mono_excess=`117817`
3. `random-3` `k=916`: LB=`74113`, BKS=`224230`, gap=`150117` (`202.552%`), mono_excess=`0`
4. `random-22` `k=913`: LB=`73373`, BKS=`222954`, gap=`149581` (`203.864%`), mono_excess=`113099`
5. `random-19` `k=938`: LB=`74293`, BKS=`223819`, gap=`149526` (`201.265%`), mono_excess=`0`
6. `random-22` `k=920`: LB=`74044`, BKS=`221677`, gap=`147633` (`199.386%`), mono_excess=`0`
7. `random-24` `k=908`: LB=`73908`, BKS=`218308`, gap=`144400` (`195.378%`), mono_excess=`0`
8. `random-11` `k=901`: LB=`72078`, BKS=`215886`, gap=`143808` (`199.517%`), mono_excess=`0`
9. `random-24` `k=905`: LB=`73662`, BKS=`215877`, gap=`142215` (`193.064%`), mono_excess=`107390`
10. `random-21` `k=885`: LB=`71339`, BKS=`213347`, gap=`142008` (`199.061%`), mono_excess=`110630`
- **`warehouse-10-20-10-2-2`** (studio): `37230` instances, `17133` closed, **`20097` open (53.98%)**, `7121` monotonicity spikes, max gap **`17803`** (`random-6 k=999`).

### Top 10 Open Targets — `warehouse-10-20-10-2-2` (studio, <=2/scen)
1. `random-6` `k=999`: LB=`86971`, BKS=`104774`, gap=`17803` (`20.47%`), mono_excess=`3651`
2. `random-1` `k=995`: LB=`87565`, BKS=`105219`, gap=`17654` (`20.161%`), mono_excess=`2495`
3. `random-1` `k=997`: LB=`87688`, BKS=`104679`, gap=`16991` (`19.377%`), mono_excess=`1955`
4. `random-4` `k=994`: LB=`87520`, BKS=`104214`, gap=`16694` (`19.074%`), mono_excess=`2821`
5. `random-6` `k=985`: LB=`85699`, BKS=`102256`, gap=`16557` (`19.32%`), mono_excess=`2233`
6. `random-2` `k=996`: LB=`89155`, BKS=`105620`, gap=`16465` (`18.468%`), mono_excess=`2516`
7. `random-2` `k=982`: LB=`87948`, BKS=`104294`, gap=`16346` (`18.586%`), mono_excess=`2944`
8. `random-5` `k=998`: LB=`88555`, BKS=`104896`, gap=`16341` (`18.453%`), mono_excess=`963`
9. `random-5` `k=999`: LB=`88570`, BKS=`104840`, gap=`16270` (`18.37%`), mono_excess=`907`
10. `random-4` `k=978`: LB=`85928`, BKS=`102185`, gap=`16257` (`18.919%`), mono_excess=`3220`
