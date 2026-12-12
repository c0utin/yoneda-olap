; Each push searches for a counterexample, except the last two witnesses.
(set-logic ALL)

; A bridge would put the endpoints in the same class without a verified edge.
(declare-const shore Int)
(declare-const bank Int)
(declare-const finance Int)
(declare-const edge Bool)
(push)
(assert (=> (= shore finance) edge)) ; clique invariant proved inductively in Lean
(assert (and (= shore bank) (= bank finance) (not edge)))
(check-sat)
(pop)

; Tagged contexts only. The C++ neighbor pairs have no grammatical role tag.
(declare-const a Int)
(declare-const b Int)
(declare-const ctxRole Int)
(push)
(assert (and (distinct a b) (= ctxRole a) (= ctxRole b)))
(check-sat)
(pop)

; Polarized profiles differ at a, even with identical positive frames.
(declare-fun anti (Int Int) Bool)
(push)
(assert (and (anti b a) (not (anti a a)) (= (anti b a) (anti a a))))
(check-sat)
(pop)

; Every morphology branch adds a nonempty prefix or replaces a suffix/prefix
; with one byte longer (ful/less, hypo/hyper, over/under).
(declare-const affix Int)
(push)
(assert (> affix 0))
(assert (or (= a (+ a affix)) (= a (+ (- a 3) 4)) (= a (+ (- a 4) 5))))
(check-sat)
(pop)

; Cross-multiply Simpson >= Jaccard on nonempty sets.
(declare-const common Int)
(define-fun smaller () Int (ite (<= a b) a b))
(define-fun total () Int (- (+ a b) common))
(push)
(assert (and (> smaller 0) (<= 0 common) (<= common smaller)))
(assert (< (* common total) (* common smaller)))
(check-sat)
(pop)

; C++ exact frame threshold and row overlap rejection, with integer counts.
(declare-const overlap Int)
(declare-const rows Int)
(declare-const opposed Bool)
(define-fun accepted () Bool
  (and (>= common 2) (>= (* 100 common) (* 60 total))
       (not opposed) (< (* 100 overlap) (* 12 rows))))
(push)
(assert accepted)
(assert (or (< (* 5 common) (* 3 total)) opposed (>= (* 25 overlap) (* 3 rows))))
(check-sat)
(pop)

; One induction step of a max fold over weighted scores for ONE term.
(declare-const x Real)
(declare-const y Real)
(declare-const bound Real)
(define-fun best ((u Real) (v Real)) Real (ite (> u v) u v))
(push)
(assert (and (<= x bound) (<= y bound)))
(assert (or (< (best x y) x) (> (best x y) bound)
            (distinct (best (best x y) y) (best x y))))
(check-sat)
(pop)

; Sufficient rank margin: the trailing document gains less than the gap.
(declare-const gain1 Real)
(declare-const gain2 Real)
(push)
(assert (and (> x y) (>= gain1 0) (>= gain2 0) (< gain2 (- x y))))
(assert (<= (+ x gain1) (+ y gain2)))
(check-sat)
(pop)

; SAT: a 30% alternative can reverse exact order 2 > 1 if its raw score is 10.
(push)
(assert (and (= x 2) (= y 1) (> x y)
             (< (best x 0) (best y (* 0.30 10)))))
(check-sat)
(pop)

; SAT: Simpson >= Jaccard does not order *different* thresholds (12% vs 5%).
(push)
(assert (and (= a 10) (= b 10) (= common 1)
             (< (* 100 common) (* 12 smaller)) (>= (* 100 common) (* 5 total))))
(check-sat)
(pop)
