#include "../MonolithDataflowLayout.h"
#include <string>

namespace
{
std::vector<std::string> CheckDataflowLayout()
{
    using namespace MonolithDataflowLayout;
    std::vector<std::string> Errors;
    auto Check=[&](bool OK,const char* Message){if (!OK) Errors.push_back(Message);};
    // A wide shared source, two parallel branches, a late consumer with
    // asymmetric input pin positions, and a dependency skipping columns.
    std::vector<Node> Nodes={{650,100,0},{180,120,1},{180,120,1},{240,280,2},{120,60,0}};
    std::vector<Edge> Edges={{0,1,1,640,50,10,40},{0,2,1,640,50,10,40},
        {1,3,5,170,50,10,60},{2,3,5,170,50,10,220},{4,3,1,110,30,10,140},{0,3,1,640,50,10,140}};
    const auto A=Arrange(Nodes,Edges,350,80);
    const auto B=Arrange(Nodes,Edges,350,80);
    Check(A.Positions[1].X>=A.Positions[0].X+730,"Wide source overlaps the next column");
    Check(A.LongEdges>0,"Test must exercise an edge skipping a column");
    for (int I=0; I<static_cast<int>(Nodes.size()); ++I)
    {
        Check(A.Positions[I].X==B.Positions[I].X && A.Positions[I].Y==B.Positions[I].Y,"Layout is not deterministic");
        for (int J=I+1; J<static_cast<int>(Nodes.size()); ++J)
            Check(!(A.Positions[I].X<A.Positions[J].X+Nodes[J].Width && A.Positions[J].X<A.Positions[I].X+Nodes[I].Width &&
                A.Positions[I].Y<A.Positions[J].Y+Nodes[J].Height && A.Positions[J].Y<A.Positions[I].Y+Nodes[I].Height),"Node rectangles overlap");
    }
    Check(A.Positions[1].Y<A.Positions[2].Y,"Consumer input pin order was inverted");
    Check(Edges.size()==6,"Shared dependencies changed");

    // High fanout must be centered among consumers instead of being left at
    // the top of a tall graph. These are 22 separate consumers of one read.
    Nodes={{200,60,0}}; Edges.clear();
    for (int I=0; I<22; ++I)
    {
        Nodes.push_back({200,80,1});
        Edges.push_back({0,I+1,1,190,30,10,40});
    }
    const auto Fanout=Arrange(Nodes,Edges,350,80);
    double Minimum=1e30,Maximum=-1e30;
    for (int I=1; I<23; ++I) {Minimum=std::min(Minimum,Fanout.Positions[I].Y);Maximum=std::max(Maximum,Fanout.Positions[I].Y);}
    Check(std::abs(Fanout.Positions[0].Y-(Minimum+Maximum)/2)<80,"Shared source is not centered on its consumers");
    Check(Fanout.Crossings==0,"Parallel fanout acquired unrelated crossings");

    // Two different pins on the SAME consumer are not a common endpoint.
    // The taller procedural branch must precede the direct cached-pose read.
    Nodes={{215,70,0},{280,195,1},{215,70,1},{180,190,2}};
    Edges={{0,1,5,190,43,22,58},{1,3,5,258,58,22,43},{2,3,5,193,43,22,75}};
    const auto Merge=Arrange(Nodes,Edges,350,80);
    const Point PA={Merge.Positions[1].X+258,Merge.Positions[1].Y+58};
    const Point PB={Merge.Positions[2].X+193,Merge.Positions[2].Y+43};
    const Point TA={Merge.Positions[3].X+22,Merge.Positions[3].Y+43};
    const Point TB={Merge.Positions[3].X+22,Merge.Positions[3].Y+75};
    Check(!Crosses(PA,TA,PB,TB),"Different ports of one consumer retain an avoidable crossing");
    // This is deliberately a data-only graph too: class names never gate
    // either crossing detection or route alignment.
    for (auto& E : Edges) E.Weight=1;
    const auto DataMerge=Arrange(Nodes,Edges,350,80);
    Check(!Crosses({DataMerge.Positions[1].X+258,DataMerge.Positions[1].Y+58},
        {DataMerge.Positions[3].X+22,DataMerge.Positions[3].Y+43},
        {DataMerge.Positions[2].X+193,DataMerge.Positions[2].Y+43},
        {DataMerge.Positions[3].X+22,DataMerge.Positions[3].Y+75}),"Data-only merge acquired a port crossing");

    // Independent cache producer with unequal node heights and pin offsets;
    // unrelated tall columns used to leave this route 14 units out of line.
    Nodes={{280,163,0},{153,70,1},{161,70,2},{200,350,0},{200,70,1},{200,70,2}};
    Edges={{0,1,5,258,58,22,43},{1,2,5,131,43,22,43},
        {3,4,5,178,50,22,43},{4,5,5,178,43,22,43}};
    const auto Route=Arrange(Nodes,Edges,350,80);
    Check(std::abs(Route.Positions[0].Y+58-Route.Positions[1].Y-43)<=1,"First single-route segment is not pin aligned");
    Check(std::abs(Route.Positions[1].Y-Route.Positions[2].Y)<=1,"Second single-route segment is not pin aligned");

    // Long pose spine with tall/asymmetric nodes, auxiliary inputs and a
    // competing branch in its columns. Auxiliary crossings may not bend it.
    Nodes={{240,260,0},{220,190,1},{250,300,2},{200,90,3},
        {260,240,4},{210,110,5},{160,70,6},{180,60,0},
        {180,60,1},{180,60,2},{180,60,3},{180,60,4},
        {240,250,1},{160,70,2}};
    Edges={{0,1,5,218,58,22,43},{1,2,5,198,43,22,75},
        {2,3,5,228,75,22,43},{3,4,5,178,43,22,58},
        {4,5,5,238,58,22,43},{5,6,5,188,43,22,43},
        {7,1,1,158,30,22,130},{8,2,1,158,30,22,210},
        {9,3,1,158,30,22,70},{10,4,1,158,30,22,160},
        {11,5,1,158,30,22,80},{12,13,5,218,58,22,43},
        {7,12,1,158,30,22,160}};
    const auto Spine=Arrange(Nodes,Edges,350,80);
    for (int I=0; I<6; ++I)
    {
        const auto& E=Edges[I];
        Check(std::abs(Spine.Positions[E.From].Y+E.FromY-Spine.Positions[E.To].Y-E.ToY)<=1,
            "Auxiliary placement bent the continuous pose spine");
    }
    for (int I=0; I<static_cast<int>(Nodes.size()); ++I)
        for (int J=I+1; J<static_cast<int>(Nodes.size()); ++J)
            Check(!(Spine.Positions[I].X<Spine.Positions[J].X+Nodes[J].Width && Spine.Positions[J].X<Spine.Positions[I].X+Nodes[I].Width &&
                Spine.Positions[I].Y<Spine.Positions[J].Y+Nodes[J].Height && Spine.Positions[J].Y<Spine.Positions[I].Y+Nodes[I].Height),
                "Spine reservation left an auxiliary node overlapping");
    Check(Arrange({}, {},350,80).Positions.empty(),"Empty graph failed");
    return Errors;
}
}

#ifdef MONOLITH_LAYOUT_STANDALONE_TEST
#include <iostream>
int main(int Argc,char**)
{
    if (Argc>1)
    {
        using namespace MonolithDataflowLayout;
        int N=0,M=0; double H=350,V=80;
        if (!(std::cin>>N>>M>>H>>V) || N<0 || M<0) return 2;
        std::vector<Node> Nodes(N); std::vector<Edge> Edges(M);
        for (auto& Item : Nodes) if (!(std::cin>>Item.Width>>Item.Height>>Item.Layer)) return 2;
        for (auto& Item : Edges)
            if (!(std::cin>>Item.From>>Item.To>>Item.Weight>>Item.FromX>>Item.FromY>>Item.ToX>>Item.ToY)) return 2;
        auto R=Arrange(Nodes,Edges,H,V);
        std::cout<<R.Crossings<<' '<<R.LongEdges<<'\n';
        for (int I=0; I<N; ++I) std::cout<<R.Positions[I].X<<' '<<R.Positions[I].Y<<' '<<R.Layers[I]<<'\n';
        return 0;
    }
    const auto Errors=CheckDataflowLayout();
    for (const auto& Error : Errors) std::cerr<<Error<<'\n';
    if (Errors.empty()) std::cout<<"Dataflow layout: wide nodes, pin order, long edges, shared fanout, determinism passed\n";
    return Errors.empty()?0:1;
}
#elif WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMonolithDataflowLayoutCoreTest,
    "Monolith.Blueprint.Layout.DataflowLongEdgesAndPins",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMonolithDataflowLayoutCoreTest::RunTest(const FString&)
{
    const auto Errors=CheckDataflowLayout();
    for (const auto& Error : Errors) AddError(UTF8_TO_TCHAR(Error.c_str()));
    return Errors.empty();
}
#endif
