// -*- mode:C++ ; compile-command: "g++ -I.. -I../include -g -c -Wall -DHAVE_CONFIG_H -DIN_GIAC csturm.cc" -*-
#include "giacPCH.h"

/*
 *  Copyright (C) 2000,14 B. Parisse, Institut Fourier, 38402 St Martin d'Heres
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <http://www.gnu.org/licenses/>.
 */
using namespace std;
#include <cmath>
#include <climits>
#include <stdexcept>
#include <map>
#include "gen.h"
#include "csturm.h"
#include "vecteur.h"
#include "modpoly.h"
#include "unary.h"
#include "symbolic.h"
#include "usual.h"
#include "sym2poly.h"
#include "solve.h"
#include "prog.h"
#include "subst.h"
#include "permu.h"
#include "series.h"
#include "alg_ext.h"
#include "ti89.h"
#include "plot.h"
#include "modfactor.h"
#include"giacintl.h"

#ifndef NO_NAMESPACE_GIAC
namespace giac {
#endif // ndef NO_NAMESPACE_GIAC
  // compute Sturm sequence of r0 and r1,
  // returns gcd (without content)
  // and compute list of quotients, coeffP, coeffR
  // such that coeffR*r_(k+2) = Q_k*r_(k+1) - coeffP_k*r_k
  gen csturm_seq(modpoly & r0,modpoly & r1,vecteur & listquo,vecteur & coeffP, vecteur & coeffR,GIAC_CONTEXT){
    listquo.clear();
    coeffP.clear();
    coeffR.clear();
    if (r0.empty())
      return r1;
    if (r1.empty())
      return r0;
    gen tmp;
    lcmdeno(r0,tmp,contextptr);
    if (ck_is_positive(-tmp,contextptr))
      r0=-r0;
    r0=r0/abs(lgcd(r0),contextptr);
    lcmdeno(r1,tmp,contextptr);
    if (ck_is_positive(-tmp,contextptr))
      r1=-r1;
    r1=r1/abs(lgcd(r0),contextptr);
    // set auxiliary constants g and h to 1
    gen g(1),h(1);
    modpoly a(r0),b(r1),quo,r;
    gen b0(1);
    for (int loop_counter=0;;++loop_counter){
      int m=int(a.size())-1;
      int n=int(b.size())-1;
      int ddeg=m-n; // should be 1 generically
      if (!n) { // if b is constant, gcd=1
	return 1;
      }
      b0=b.front();
      if (b.front().type==_VECT) {
	// ddeg should be even if b0 is a _POLY1
	if (ddeg%2==0)
	  *logptr(contextptr) << gettext("Singular parametric Sturm sequence ") << a << "/" << b << endl;
      }
      else
	b0=abs(b.front(),contextptr); 
      coeffP.push_back(pow(b0,ddeg+1));
      DivRem(coeffP.back()*a,b,0,quo,r);
      listquo.push_back(quo);
      coeffR.push_back(g*pow(h,ddeg));
      if (r.empty()){
	return b/abs(lgcd(b),contextptr);
      }
      // remainder is non 0, loop continue: a <- b
      a=b;
      // now divides r by g*h^(m-n) and change sign, result is the new b
      b= -r/coeffR.back();
      g=b0;
      h=pow(b0,ddeg)/pow(h,ddeg-1);
    } // end while loop
  }

  int csturm_square(const gen & p,const gen & a,const gen & b,gen& pgcd,GIAC_CONTEXT){
    return -1;
  }

  vecteur crationalroot(polynome & p,bool complexe){
    vectpoly v;
    int i=1;
    polynome qrem;
    environment * env= new environment;
    env->complexe=complexe || !is_zero(im(p,context0));
    vecteur w;
    if (!do_linearfind(p,env,qrem,v,w,i))
      w.clear();
    delete env;
    p=qrem;
    return w;
  }

  static gen round2util(const gen & num,const gen & den,int n){
    if (num.type==_CPLX){
      gen r=round2util(*num._CPLXptr,den,n);
      gen i=round2util(*(num._CPLXptr+1),den,n);
      return r+cst_i*i;
    }
    // num must be a _ZINT
    mpz_t tmp1,tmp2;
    mpz_init_set(tmp1,*num._ZINTptr);
    mpz_mul_2exp(tmp1,tmp1,n+1); // tmp1=2^(n+1)*num
    mpz_add(tmp1,tmp1,*den._ZINTptr); //      + den
    mpz_init_set(tmp2,*den._ZINTptr);
    mpz_mul_ui(tmp2,tmp2,2); // tmp2=2*den
    mpz_fdiv_q(tmp1,tmp1,tmp2);
    gen res=tmp1;
    mpz_clear(tmp1); mpz_clear(tmp2);
    return res;
  }

  void in_round2(gen & x,const gen & deuxn, int n){
    if (x.type==_INT_ || x.type==_ZINT)
      return ;
    if (x.type==_FRAC && x._FRACptr->den.type==_CPLX)
      x=fraction(x._FRACptr->num*conj(x._FRACptr->den,context0),x._FRACptr->den.squarenorm(context0));
    if (x.type==_FRAC && x._FRACptr->den.type==_ZINT && 
	(x._FRACptr->num.type==_ZINT || 
	 (x._FRACptr->num.type==_CPLX && x._FRACptr->num._CPLXptr->type==_ZINT && (x._FRACptr->num._CPLXptr+1)->type==_ZINT)) 
	){
      gen num=x._FRACptr->num,d=x._FRACptr->den;
      x=round2util(num,d,n);
      x=x/deuxn;
      return;
    }
    x=_floor(x*deuxn+plus_one_half,context0)/deuxn;
  }

  void round2(gen & x,int n){
    if (x.type==_INT_ || x.type==_ZINT)
      return ;
    gen deuxn;
    if (n<30)
      deuxn = (1<<n);
    else {
      mpz_t tmp;
      mpz_init_set_si(tmp,1);
      mpz_mul_2exp(tmp,tmp,n);
      deuxn=tmp;
      mpz_clear(tmp);
    }
    in_round2(x,deuxn,n);
  }

  void round2(gen & x,const gen & deuxn,GIAC_CONTEXT){
    if (x.type==_INT_ || x.type==_ZINT)
      return;
    if (x.type!=_FRAC)
      x=_floor(x*deuxn+plus_one_half,context0)/deuxn;
    else {
      gen n=x._FRACptr->num,d=x._FRACptr->den;
      if (d.type==_INT_){
	int di=d.val,ni=1;
	while (di>1){ di=di>>1; ni=ni<<1;}
	if (ni==d.val)
	  return;
      }
      n=2*n*deuxn+d;
      x=iquo(n,2*d)/deuxn;
    }
  }


  gen _realroot(const gen & g,GIAC_CONTEXT){
    gen tmp=_proot(g,contextptr);
    if (tmp.type==_VECT){
      vecteur res;
      const_iterateur it=tmp._VECTptr->begin(),itend=tmp._VECTptr->end();
      for (;it!=itend;++it){
	if (is_real(*it,contextptr))
	  res.push_back(*it);
      }
      tmp=res;
    }
    return tmp;
  }

  // NumOS: isolation of the real roots of a polynomial with whole coefficients. The method
  // (Vincent, Akritas, Strzebonski) is VAS_positive_roots of csturm.cc, from KhiCAS for
  // Casio 1.4.9-57 (zcsturm.cc of 2022-04-27) and Giac 2.1.0 (2026-12-15), GPL-3.0-or-later.
  // Different here: bounds are counted in bits and not in doubles, which end at 2^1023; the
  // precision is relative to the root; the work has a limit; an interval that is not
  // resolved is a failure and is not left out.

  // The exact length of a whole number: mpz_sizeinbase of gmp_replacements.h counts the
  // sign and the end of the text too.
  static int numos_bits(const gen & g){
#ifdef USE_GMP_REPLACEMENTS
    if (g.type==_ZINT)
      return mp_count_bits((mp_int *)g._ZINTptr);
#endif
    return sizeinbase2(g);
  }

  // The number of changes of sign in f, f[0]!=0. If there are any, its positive roots are
  // below 2^expo: the local maximum quadratic bound of Akritas.
  static int numos_variations(const modpoly & f,int & expo){
    const int n=int(f.size()),lead=fastsign(f[0],context0);
    int res=0,previous=1;
    vector<int> sign(n),bits(n),used(n,1);
    for (int i=0;i<n;++i){
      sign[i]=lead*fastsign(f[i],context0);
      if (!sign[i])
	continue;
      bits[i]=numos_bits(f[i]);
      if (sign[i]<0){
	int least=INT_MAX;
	for (int j=i-1;j>=0;--j){
	  if (sign[j]>0){
	    const int top=bits[i]-bits[j]+1+used[j]++,d=i-j;
	    least=std::min(least,top>0?(top+d-1)/d:-(-top/d));
	  }
	}
	expo=res?std::max(expo,least):least;
      }
      res+=sign[i]!=previous;
      previous=sign[i];
    }
    return res;
  }

  // The sign of p at a fraction or a whole number.
  static int numos_sign_at(const modpoly & p,const gen & x){
    const bool frac=x.type==_FRAC;
    const gen num=frac?x._FRACptr->num:x,den=frac?x._FRACptr->den:gen(1);
    gen value=p[0],power=1;
    for (unsigned i=1;i<p.size();++i){
      power=power*den;
      value=value*num+p[i]*power;
    }
    return fastsign(value,context0);
  }

  static gen numos_power2(int n){
    const gen p=pow(plus_two,absint(n));
    return n<0?inv(p,context0):p;
  }

  static int numos_expo(const gen & x){ // 2^(res-1) < x < 2^(res+1)
    return x.type==_FRAC?numos_bits(x._FRACptr->num)-numos_bits(x._FRACptr->den):numos_bits(x);
  }

  // The root of p between a and b, 0<=a, all of them above 2^low. A root that is a
  // fraction can stay one, any other one becomes the nearest number in double precision.
  static bool numos_refine(const modpoly & p,gen a,gen b,int low,vecteur & res,double & work){
    int s=numos_sign_at(p,a);
    if (!s) // a is another root
      s=numos_sign_at(derivative(p),a);
    if (is_strictly_greater(numos_power2(low),a,context0))
      a=numos_power2(low);
    const double n=double(p.size()),size=6*n*(sizeinbase2(p)/28+n*(56+numos_bits(a.type==_FRAC?a._FRACptr->den:a))/28+20);
    for (;;){
      if ((work-=size)<0)
	return false;
      const int ea=numos_expo(a),eb=numos_expo(b);
      const gen middle=eb-ea>4?numos_power2((ea+eb)/2):(a+b)/2;
      if (is_strictly_greater(a,(b-a)*numos_power2(56),context0)){
	const int shift=64-numos_expo(middle);
	const gen big=middle*numos_power2(shift);
	const double root=std::ldexp(evalf_double(big.type==_FRAC?iquo(big._FRACptr->num,big._FRACptr->den):big,1,context0)._DOUBLE_val,-shift);
	res.push_back(root);
	return root<1e300 && root>1e-300;
      }
      const int here=numos_sign_at(p,middle);
      if (!here){
	res.push_back(middle);
	return true;
      }
      (here==s?a:b)=middle;
    }
  }

  // x=(a*y+b)/(c*y+d) with y>0 is a root when y is one of f
  struct numos_vas_t {
    gen a,b,c,d;
    modpoly f;
  };

  // The positive roots of p, which has no multiple root and not the root 0.
  static bool numos_positive_roots(const modpoly & p,vecteur & res,double & work){
    int high,low;
    if (!numos_variations(p,high))
      return true;
    modpoly r(p);
    reverse(r.begin(),r.end());
    numos_variations(r,low);
    low=-low;
    const numos_vas_t start={1,0,0,1,p};
    vector<numos_vas_t> todo(1,start);
    while (!todo.empty()){
      numos_vas_t t=todo.back();
      todo.pop_back();
      modpoly & f=t.f;
      const int n=int(f.size());
      int expo;
      const int v=numos_variations(f,expo);
      if (!v)
	continue;
      if (v==1){
	const gen one=t.b/t.d,other=is_zero(t.c)?numos_power2(high):t.a/t.c;
	const bool up=is_strictly_greater(other,one,context0);
	if (!numos_refine(p,up?one:other,up?other:one,low,res,work))
	  return false;
	continue;
      }
      if ((work-=0.5*n*n*(sizeinbase2(f)/28+8))<0)
	return false;
      r=f;
      reverse(r.begin(),r.end());
      numos_variations(r,expo);
      if (expo<=0){ // no root below 2^-expo: y=2^-expo*(y+1)
	const gen by=numos_power2(-expo);
	gen power=1;
	for (int i=n-2;i>=0;--i){
	  power=power*by;
	  f[i]=f[i]*power;
	}
	t.a=t.a*by; t.c=t.c*by;
      }
      else { // y=1/(y+1), for the roots below 1
	r=taylor(r,1);
	if (is_zero(r.back())) // the root y=1 is found just below
	  r.pop_back();
	const numos_vas_t below={t.b,t.a+t.b,t.d,t.c+t.d,r};
	if (numos_variations(r,expo)) // so there are never more waiting than roots
	  todo.push_back(below);
      }
      f=taylor(f,1);
      t.b=t.a+t.b; t.d=t.c+t.d;
      if (is_zero(f.back())){
	res.push_back(t.b/t.d);
	f.pop_back();
      }
      todo.push_back(t);
    }
    return true;
  }

  static bool numos_less(const gen & a,const gen & b){
    return is_strictly_greater(b,a,context0);
  }

  // The different real roots of p, from the least one. 1: all of them, proven. 0: given up.
  // -1: a coefficient is not a whole number or a fraction.
  int numos_real_roots(const modpoly & w,vecteur & res){
    for (unsigned i=0;i<w.size();++i){
      if (!is_integer(w[i]) && !(w[i].type==_FRAC && is_integer(w[i]._FRACptr->num) && is_integer(w[i]._FRACptr->den)))
	return -1;
    }
    modpoly p(w);
    gen den;
    lcmdeno(p,den,context0);
    vecteur positive,negative;
    bool zero=false;
    for (;is_zero(p.back());zero=true)
      p.pop_back();
    const modpoly g=gcd(p,derivative(p),0);
    if (g.size()>1)
      p=operator_div(p,g,0);
    lcmdeno(p,den,context0);
    p=divvecteur(p,lgcd(p));
    double work=2e8; // about the additions of digits
    if (!numos_positive_roots(p,positive,work))
      return 0;
    for (int i=int(p.size())-2;i>=0;i-=2)
      p[i]=-p[i];
    if (!numos_positive_roots(p,negative,work))
      return 0;
    sort(positive.begin(),positive.end(),numos_less);
    sort(negative.begin(),negative.end(),numos_less);
    res.clear();
    for (int i=int(negative.size())-1;i>=0;--i)
      res.push_back(-negative[i]);
    if (zero)
      res.push_back(0);
    res=mergevecteur(res,positive);
    return 1;
  }
#ifndef NO_NAMESPACE_GIAC
} // namespace giac
#endif // ndef NO_NAMESPACE_GIAC
