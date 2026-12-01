#pragma once

// Pure numeric animation-state-machine geometry. No UObject, project or asset data.
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <random>
#include <vector>

namespace MonolithStateMachineLayout
{
struct Point { double X=0, Y=0; };
struct Node { double X=0, Y=0, Width=0, Height=0; bool Entry=false; };
struct Transition
{
    int From=-1, To=-1, Ordinal=0, Count=1;
    double Width=33, Height=33;
    bool Bidirectional=false;
};
struct EntryLink { int From=-1, To=-1; };
struct Rect { double X=0,Y=0,W=0,H=0; };
struct Badge { Rect Bounds; Point Center, Direction; int From=-1,To=-1; };
struct Wire { Point A,B; int From=-1,To=-1; };
struct Geometry { std::vector<Badge> Badges; std::vector<Wire> Wires; };
struct Quality
{
    int StateOverlaps=0, BadgeStateOverlaps=0, BadgeClearanceViolations=0, WireStateOverlaps=0, Crossings=0;
    double Penalty=0;
    bool Clear() const { return StateOverlaps==0 && BadgeStateOverlaps==0 && BadgeClearanceViolations==0 && WireStateOverlaps==0; }
};
inline Point Center(const Rect& R) { return {R.X+R.W/2,R.Y+R.H/2}; }
inline double Length(Point P) { return std::hypot(P.X,P.Y); }
inline double Cross(Point A,Point B) { return A.X*B.Y-A.Y*B.X; }
inline Rect Bounds(const Node& N,Point P) { return {P.X,P.Y,N.Width,N.Height}; }
inline Point Closest(const Rect& R,Point P)
{
    const double X=std::clamp(P.X,R.X,R.X+R.W),Y=std::clamp(P.Y,R.Y,R.Y+R.H);
    const Point Candidates[]={{R.X,Y},{X,R.Y+R.H},{R.X+R.W,Y},{X,R.Y}};
    Point Best; double Distance=std::numeric_limits<double>::max();
    for (Point C : Candidates)
    {
        const double D=(C.X-P.X)*(C.X-P.X)+(C.Y-P.Y)*(C.Y-P.Y);
        if (D<Distance) { Distance=D; Best=C; }
    }
    return Best;
}
inline bool SegmentHits(Point A,Point B,Rect R,double Margin=5)
{
    R.X-=Margin;R.Y-=Margin;R.W+=2*Margin;R.H+=2*Margin;
    double Lo=0,Hi=1;
    const double Starts[]={A.X,A.Y},Deltas[]={B.X-A.X,B.Y-A.Y};
    const double Mins[]={R.X,R.Y},Maxs[]={R.X+R.W,R.Y+R.H};
    for (int I=0;I<2;++I)
    {
        if (std::abs(Deltas[I])<1e-8) { if (Starts[I]<Mins[I] || Starts[I]>Maxs[I]) return false; }
        else
        {
            double L=(Mins[I]-Starts[I])/Deltas[I],U=(Maxs[I]-Starts[I])/Deltas[I];
            if (L>U) std::swap(L,U);
            Lo=std::max(Lo,L);Hi=std::min(Hi,U);if (Lo>Hi) return false;
        }
    }
    return true;
}
inline Geometry Predict(const std::vector<Node>& Nodes,const std::vector<Transition>& Transitions,
                        const std::vector<EntryLink>& Entries,const std::vector<Point>& Positions)
{
    Geometry G;
    for (const Transition& T : Transitions)
    {
        const Rect A=Bounds(Nodes[T.From],Positions[T.From]),B=Bounds(Nodes[T.To],Positions[T.To]);
        const Point AC=Center(A),BC=Center(B),Seed={(AC.X+BC.X)/2,(AC.Y+BC.Y)/2};
        const Point Start=Closest(A,Seed),End=Closest(B,Seed);
        Point D={End.X-Start.X,End.Y-Start.Y};if (Length(D)<1e-6) D={10,0};
        const double L=Length(D);const Point Unit={D.X/L,D.Y/L},Normal={Unit.Y,-Unit.X};
        const double Offset=T.Ordinal-(T.Count-1)*.5;
        // Same int truncation and 24-unit normal offset as the native widget.
        Rect R={static_cast<double>(static_cast<int>(Start.X+D.X*.5+24*Normal.X-T.Width*.5+Unit.X*Offset*T.Width)),
                static_cast<double>(static_cast<int>(Start.Y+D.Y*.5+24*Normal.Y-T.Height*.5+Unit.Y*Offset*T.Width)),T.Width,T.Height};
        G.Badges.push_back({R,Center(R),Unit,T.From,T.To});
        if (T.Ordinal==0)
        {
            G.Wires.push_back({{Start.X+6*Normal.X,Start.Y+6*Normal.Y},{End.X+6*Normal.X,End.Y+6*Normal.Y},T.From,T.To});
        }
        if (T.Bidirectional) G.Wires.push_back({{End.X-6*Normal.X,End.Y-6*Normal.Y},{Start.X-6*Normal.X,Start.Y-6*Normal.Y},T.To,T.From});
    }
    for (const EntryLink& E : Entries)
    {
        const Rect A=Bounds(Nodes[E.From],Positions[E.From]),B=Bounds(Nodes[E.To],Positions[E.To]);
        const Point Start={A.X+A.W,A.Y+A.H/2};
        G.Wires.push_back({Start,Closest(B,Start),E.From,E.To});
    }
    return G;
}
inline Quality Evaluate(const std::vector<Node>& Nodes,const std::vector<Transition>& Transitions,
                        const std::vector<EntryLink>& Entries,const std::vector<Point>& Positions,bool CountCrossings=false)
{
    Quality Q;const Geometry G=Predict(Nodes,Transitions,Entries,Positions);
    for (size_t I=0;I<Nodes.size();++I) for (size_t J=I+1;J<Nodes.size();++J)
    {
        const Rect A=Bounds(Nodes[I],Positions[I]),B=Bounds(Nodes[J],Positions[J]);
        const double X=std::min(A.X+A.W+12,B.X+B.W+12)-std::max(A.X-12,B.X-12);
        const double Y=std::min(A.Y+A.H+12,B.Y+B.H+12)-std::max(A.Y-12,B.Y-12);
        if (X>0 && Y>0) { ++Q.StateOverlaps; Q.Penalty+=1e6+100*X*Y; }
    }
    for (const Badge& B : G.Badges) for (size_t I=0;I<Nodes.size();++I)
    {
        const Rect R=Bounds(Nodes[I],Positions[I]);
        const double X=std::max({R.X-6-B.Center.X,0.,B.Center.X-R.X-R.W-6});
        const double Y=std::max({R.Y-6-B.Center.Y,0.,B.Center.Y-R.Y-R.H-6});
        const double Radius=std::max(B.Bounds.W,B.Bounds.H)/2,D=std::hypot(X,Y);
        if (D<Radius) { ++Q.BadgeStateOverlaps;Q.Penalty+=1000+60*(Radius-D)*(Radius-D); }
    }
    for (size_t I=0;I<G.Badges.size();++I) for (size_t J=I+1;J<G.Badges.size();++J)
    {
        const Badge& A=G.Badges[I];const Badge& B=G.Badges[J];
        if (A.From==B.From && A.To==B.To) continue; // Native same-pair icons touch by design.
        const double Limit=(std::max(A.Bounds.W,A.Bounds.H)+std::max(B.Bounds.W,B.Bounds.H))/2+4;
        const double D=std::hypot(A.Center.X-B.Center.X,A.Center.Y-B.Center.Y);
        if (D<Limit) { ++Q.BadgeClearanceViolations;Q.Penalty+=100+12*(Limit-D)*(Limit-D); }
    }
    for (const Wire& W : G.Wires) for (size_t I=0;I<Nodes.size();++I)
        if (static_cast<int>(I)!=W.From && static_cast<int>(I)!=W.To && SegmentHits(W.A,W.B,Bounds(Nodes[I],Positions[I])))
        { ++Q.WireStateOverlaps;Q.Penalty+=6000; }
    if (CountCrossings) for (size_t I=0;I<G.Wires.size();++I) for (size_t J=I+1;J<G.Wires.size();++J)
    {
        const Wire& A=G.Wires[I];const Wire& B=G.Wires[J];
        if (A.From==B.From || A.From==B.To || A.To==B.From || A.To==B.To) continue;
        const Point R={A.B.X-A.A.X,A.B.Y-A.A.Y},S={B.B.X-B.A.X,B.B.Y-B.A.Y},D={B.A.X-A.A.X,B.A.Y-A.A.Y};
        const double C=Cross(R,S);if (std::abs(C)<1e-8) continue;
        const double T=Cross(D,S)/C,U=Cross(D,R)/C;
        if (T>0 && T<1 && U>0 && U<1) ++Q.Crossings;
    }
    return Q;
}
inline void PositionEntries(const std::vector<Node>& Nodes,const std::vector<EntryLink>& Entries,std::vector<Point>& P)
{
    for (const EntryLink& E : Entries)
        P[E.From]={P[E.To].X-Nodes[E.From].Width-160,P[E.To].Y+(Nodes[E.To].Height-Nodes[E.From].Height)/2};
}
inline std::vector<Point> Arrange(const std::vector<Node>& Nodes,const std::vector<Transition>& Transitions,const std::vector<EntryLink>& Entries)
{
    std::vector<Point> Original;std::vector<int> States;
    for (size_t I=0;I<Nodes.size();++I) { Original.push_back({Nodes[I].X,Nodes[I].Y});if (!Nodes[I].Entry) States.push_back(static_cast<int>(I)); }
    if (Evaluate(Nodes,Transitions,Entries,Original).Clear() || States.empty()) return Original;
    std::vector<Point> Best=Original;Quality BestQ=Evaluate(Nodes,Transitions,Entries,Best,true);
    std::mt19937 Random(8398);std::uniform_real_distribution<double> Unit(0,1);
    auto Quantize=[](std::vector<Point>& P){for (Point& V : P) {V.X=std::round(V.X);V.Y=std::round(V.Y);}};
    auto Improve=[&](std::vector<Point> P,int Steps)
    {
        PositionEntries(Nodes,Entries,P);Quantize(P);
        double Cost=Evaluate(Nodes,Transitions,Entries,P).Penalty;
        for (int Step=0;Step<Steps && Cost>0;++Step)
        {
            const int Index=States[Random()%States.size()];const Point Old=P[Index];
            const double Scale=Step<Steps*2/3 ? 18.:6.;
            P[Index].X+=std::round((Unit(Random)*2-1)*Scale);P[Index].Y+=std::round((Unit(Random)*2-1)*Scale);
            PositionEntries(Nodes,Entries,P);
            const double Candidate=Evaluate(Nodes,Transitions,Entries,P).Penalty;
            const double T=std::max(.2,700*std::pow(1.-static_cast<double>(Step)/Steps,3));
            if (Candidate<=Cost || Unit(Random)<std::exp(std::min(0.,(Cost-Candidate)/T))) Cost=Candidate;
            else { P[Index]=Old;PositionEntries(Nodes,Entries,P); }
        }
        const Quality Q=Evaluate(Nodes,Transitions,Entries,P,true);
        if (Q.Penalty<BestQ.Penalty || (Q.Penalty==BestQ.Penalty && Q.Crossings<BestQ.Crossings)) {Best=P;BestQ=Q;}
    };
    const int StepBudget=std::clamp(static_cast<int>(1000000/(Transitions.size()*Transitions.size()+Nodes.size()*Nodes.size()+1)),8,800);
    // Prefer compact variations of the existing layout for small machines.
    if (States.size()<=6) for (double Expand : {1.5,2.,3.})
    {
        auto P=Original;
        for (int I : States) {P[I].X*=1.2;P[I].Y*=Expand;}
        Improve(P,StepBudget);if (BestQ.Clear()) return Best;
    }
    // Dense machines need empty corridors. Try deterministic convex orders,
    // using topology to rank crossing counts, without reordering Graph.Nodes.
    if (!Entries.empty())
    {
        const auto It=std::find(States.begin(),States.end(),Entries[0].To);
        if (It!=States.end()) std::iter_swap(States.begin(),It);
    }
    double Width=0;for (int I : States) Width=std::max(Width,Nodes[I].Width);
    const double Pi=3.14159265358979323846;
    std::vector<int> Order=States;
    for (int Trial=0;Trial<24;++Trial)
    {
        if (Trial>0 && Order.size()>2) std::swap(Order[1+Random()%(Order.size()-1)],Order[1+Random()%(Order.size()-1)]);
        const double Radius=std::max(520.,Width*States.size()/3.)*(1.+(Trial/8)*.25);
        auto P=Original;
        for (size_t J=0;J<Order.size();++J)
        {
            const int I=Order[J];const double Angle=Pi+2*Pi*J/Order.size()+(J ? (Unit(Random)-.5)*.16:0);
            P[I]={Radius*std::cos(Angle)-Nodes[I].Width/2,Radius*.72*std::sin(Angle)-Nodes[I].Height/2};
        }
        Improve(P,std::min(400,StepBudget));
        if (BestQ.Clear() && Trial>=5) break;
    }
    return Best;
}
}
